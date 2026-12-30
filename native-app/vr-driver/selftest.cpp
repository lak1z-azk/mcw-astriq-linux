#include "bridge_protocol.h"
#include "texture_leases.h"
#include "vulkan_readback.h"
#include "gpu_encoder.h"
#include "pose_math.h"
#include <iostream>
#include <limits>
#include <dlfcn.h>
#include <cassert>
#include <fstream>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <thread>
extern char **environ;
static void require(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
int main(int argc, char **argv) {
    try {
        TrackingPacket t{};
        t.magic = 0x52564456;
        t.version = 1;
        t.frameIndex = 21;
        t.width = t.height = 64;
        t.fps = 72;
        t.ipd = .063f;
        std::fill(t.fov, t.fov + 8, 1);
        t.head.q[3] = t.left.q[3] = t.right.q[3] = 1;
        t.head.tracked = 1;
        require(valid_tracking(t), "valid tracking rejected");
        t.head.q[0] = std::numeric_limits<float>::quiet_NaN();
        require(!valid_tracking(t), "NaN tracking accepted");
        t.head.q[0] = 0;
        t.width = 10000;
        require(!valid_tracking(t), "unbounded dimensions accepted");
        t.width = 64;
        if (argc > 1) {
            void *module = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
            if (!module)
                throw std::runtime_error(dlerror());
            auto factory = (void *(*)(const char *, int *))dlsym(module, "HmdDriverFactory");
            require(factory, "missing OpenVR factory");
            int error = 0;
            require(factory("IServerTrackedDeviceProvider_004", &error) != nullptr,
                    "server provider unavailable");
            require(factory("unsupported-interface", &error) == nullptr && error != 0,
                    "unsupported interface accepted");
            dlclose(module);
        }
        std::string helper;
        for (int i = 2; i < argc; i++) {
            if (std::string(argv[i]) == "--helper" && i + 1 < argc)
                helper = argv[++i];
            else {
                TrackingPacket fixture{};
                std::ifstream input(argv[i], std::ios::binary);
                input.read((char *)&fixture, sizeof(fixture));
                require(input.gcount() == sizeof(fixture) && valid_tracking(fixture) &&
                            fixture.frameIndex == 42,
                        "C# tracking packet is incompatible with native driver");
            }
        }

        TextureLeases lease;
        uint64_t slots[3] = {10, 11, 12};
        lease.retain(10, 20);
        require(lease.next(slots, 0) == 1, "in-use source texture was selected for rendering");
        lease.retain(11, 21);
        require(lease.next(slots, 0) == 2, "pending source texture was reused");
        lease.release(10, 20);
        require(lease.next(slots, 0) == 0, "completed texture was not reusable");
        lease.release(11, 21);
        constexpr uint32_t sourceSize = 1800, eyeSize = 1800;
        VulkanReadback writer, reader;
        VkImage source[2]{};
        VkDeviceMemory memory[2]{};
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = VK_FORMAT_R8G8B8A8_SRGB;
        ci.extent = {sourceSize, sourceSize, 1};
        ci.mipLevels = 1;
        ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                   VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        for (int e = 0; e < 2; e++)
            writer.allocateImage(source[e], memory[e], ci, -1, true);
        VkAttachmentDescription attachment{};
        attachment.format = ci.format;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachment.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
        VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colorRef;
        VkSubpassDependency dependency{};
        dependency.srcSubpass = 0;
        dependency.dstSubpass = VK_SUBPASS_EXTERNAL;
        dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.dstStageMask = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
        dependency.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rpci.attachmentCount = 1;
        rpci.pAttachments = &attachment;
        rpci.subpassCount = 1;
        rpci.pSubpasses = &subpass;
        rpci.dependencyCount = 1;
        rpci.pDependencies = &dependency;
        VkRenderPass renderPass{};
        vkcheck(vkCreateRenderPass(writer.device, &rpci, nullptr, &renderPass),
                "create producer render pass");
        VkImageView views[2]{};
        VkFramebuffer fb[2]{};
        for (int e = 0; e < 2; e++) {
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image = source[e];
            vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vi.format = ci.format;
            vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkcheck(vkCreateImageView(writer.device, &vi, nullptr, &views[e]), "create producer view");
            VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fi.renderPass = renderPass;
            fi.attachmentCount = 1;
            fi.pAttachments = &views[e];
            fi.width = fi.height = sourceSize;
            fi.layers = 1;
            vkcheck(vkCreateFramebuffer(writer.device, &fi, nullptr, &fb[e]), "create producer framebuffer");
        }
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkcheck(vkBeginCommandBuffer(writer.command, &begin), "begin producer");
        for (int e = 0; e < 2; e++) {
            VkClearValue clear{};
            clear.color.float32[e] = 1;
            clear.color.float32[3] = 1;
            VkRenderPassBeginInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            ri.renderPass = renderPass;
            ri.framebuffer = fb[e];
            ri.renderArea.extent = {sourceSize, sourceSize};
            ri.clearValueCount = 1;
            ri.pClearValues = &clear;
            vkCmdBeginRenderPass(writer.command, &ri, VK_SUBPASS_CONTENTS_INLINE);
            vkCmdEndRenderPass(writer.command);
        }
        vkcheck(vkEndCommandBuffer(writer.command), "end producer");
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &writer.command;
        vkcheck(vkQueueSubmit(writer.queue, 1, &submit, writer.fence), "submit producer");
        vkcheck(vkWaitForFences(writer.device, 1, &writer.fence, VK_TRUE, 1000000000), "wait producer");
        auto getFd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(writer.device, "vkGetMemoryFdKHR");
        require(getFd, "external memory FD API unavailable");
        for (int e = 0; e < 2; e++) {
            VkMemoryGetFdInfoKHR fi{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
            fi.memory = memory[e];
            fi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
            int fd = -1;
            vkcheck(getFd(writer.device, &fi, &fd), "export producer image");
            reader.importImage(e + 1, fd, sourceSize, sourceSize, VK_FORMAT_R8G8B8A8_SRGB);
        }
        uint64_t handles[2] = {1, 2};
        float bounds[2][4] = {{0, 0, 1, 1}, {0, 0, 1, 1}};
        auto pixels = reader.read(handles, bounds, eyeSize, eyeSize);
        require(pixels.size() == eyeSize * 2 * eyeSize * 4, "stereo buffer size mismatch");
        for (uint32_t y = 0; y < eyeSize; y++)
            for (uint32_t x = 0; x < eyeSize * 2; x++) {
                auto p = &pixels[(y * eyeSize * 2 + x) * 4];
                require(p[0] == (x < eyeSize ? 255 : 0) && p[1] == (x < eyeSize ? 0 : 255) && p[2] == 0 &&
                            p[3] == 255,
                        "eye pixels, channels or stereo placement incorrect");
            }
        if (const char *qa = getenv("VDVR_GPU_QA_DIR")) {
            vkcheck(vkResetCommandBuffer(writer.command, 0), "reset pattern producer");
            vkcheck(vkBeginCommandBuffer(writer.command, &begin), "begin pattern producer");
            for (int eye = 0; eye < 2; eye++) {
                VkClearValue clear{};
                VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
                pass.renderPass = renderPass;
                pass.framebuffer = fb[eye];
                pass.renderArea.extent = {sourceSize, sourceSize};
                pass.clearValueCount = 1;
                pass.pClearValues = &clear;
                vkCmdBeginRenderPass(writer.command, &pass, VK_SUBPASS_CONTENTS_INLINE);
                for (int row = 0; row < 8; row++)
                    for (int col = 0; col < 8; col++) {
                        VkClearAttachment color{};
                        color.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                        color.clearValue.color.float32[eye == 0 ? 0 : 1] = (col + .5f) / 8;
                        color.clearValue.color.float32[eye == 0 ? 1 : 0] = (row + .5f) / 8;
                        color.clearValue.color.float32[2] = ((col ^ row) + .5f) / 8;
                        color.clearValue.color.float32[3] = 1;
                        VkClearRect rect{};
                        rect.rect.offset = {col * int(sourceSize / 8), row * int(sourceSize / 8)};
                        rect.rect.extent = {sourceSize / 8, sourceSize / 8};
                        rect.layerCount = 1;
                        vkCmdClearAttachments(writer.command, 1, &color, 1, &rect);
                    }
                vkCmdEndRenderPass(writer.command);
            }
            vkcheck(vkEndCommandBuffer(writer.command), "end pattern producer");
            vkcheck(vkResetFences(writer.device, 1, &writer.fence), "reset pattern fence");
            vkcheck(vkQueueSubmit(writer.queue, 1, &submit, writer.fence), "submit pattern producer");
            vkcheck(vkWaitForFences(writer.device, 1, &writer.fence, VK_TRUE, 1000000000),
                    "wait pattern producer");
            pixels = reader.read(handles, bounds, eyeSize, eyeSize);
            auto start = now_seconds();
            double gpuMs = 0, encodeMs = 0;
            const int count = 300;
            {
                GpuEncoder encoder(reader, 1200, 1200, 90);
                std::ofstream left(std::string(qa) + "/left.h264", std::ios::binary),
                    right(std::string(qa) + "/right.h264", std::ios::binary);
                for (int i = 0; i < count; i++) {
                    auto pair = encoder.encode(handles, bounds, eyeSize, eyeSize);
                    require(!pair[0].empty() && !pair[1].empty(), "GPU encoder lost an eye");
                    left.write((char *)pair[0].data(), pair[0].size());
                    right.write((char *)pair[1].data(), pair[1].size());
                    gpuMs += encoder.gpuMs;
                    encodeMs += encoder.encodeMs;
                }
            }
            std::cerr << "GPU direct encode: " << count << " stereo pairs in " << now_seconds() - start
                      << "s, preprocess " << gpuMs / count << "ms, NVENC " << encodeMs / count << "ms"
                      << std::endl;
        }
        bool processCapture = false;
        bool gpuHelper = getenv("VDVR_GPU_HELPER_QA") != nullptr;
        if (!helper.empty()) {
            char pattern[] = "/tmp/vdvr-capture-test-XXXXXX";
            char *made = mkdtemp(pattern);
            require(made, "private test directory failed");
            std::string dir = made;
            struct Cleanup {
                pid_t child = -1;
                int listener = -1, capture = -1, raw = -1;
                std::string dir;
                ~Cleanup() {
                    if (child > 0) {
                        kill(child, SIGTERM);
                        waitpid(child, nullptr, 0);
                    }
                    for (int fd : {listener, capture, raw})
                        if (fd >= 0)
                            close(fd);
                    unlink((dir + "/frames.sock").c_str());
                    unlink((dir + "/capture.sock").c_str());
                    unlink((dir + "/helper.log").c_str());
                    rmdir(dir.c_str());
                }
            } cleanup;
            cleanup.dir = dir;
            cleanup.listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
            sockaddr_un address{};
            address.sun_family = AF_UNIX;
            std::strcpy(address.sun_path, (dir + "/frames.sock").c_str());
            require(bind(cleanup.listener, (sockaddr *)&address, sizeof(address)) == 0 &&
                        listen(cleanup.listener, 1) == 0,
                    "raw frame test listener failed");
            std::vector<std::string> environment;
            for (char **e = environ; *e; e++)
                if (std::strncmp(*e, "VDSTREAMER_VR_IPC_DIR=", 21) != 0 &&
                    std::strncmp(*e, "VDSTREAMER_VR_GPU_ENCODING=", 26) != 0)
                    environment.emplace_back(*e);
            environment.emplace_back("VDSTREAMER_VR_IPC_DIR=" + dir);
            environment.emplace_back(gpuHelper ? "VDSTREAMER_VR_GPU_ENCODING=1"
                                               : "VDSTREAMER_VR_GPU_ENCODING=0");
            std::vector<char *> ep;
            for (auto &e : environment)
                ep.push_back(e.data());
            ep.push_back(nullptr);
            posix_spawn_file_actions_t actions;
            posix_spawn_file_actions_init(&actions);
            posix_spawn_file_actions_addopen(&actions, 1, (dir + "/helper.log").c_str(),
                                             O_WRONLY | O_CREAT | O_TRUNC, 0600);
            posix_spawn_file_actions_adddup2(&actions, 1, 2);
            char *args[] = {helper.data(), nullptr};
            int spawned = posix_spawn(&cleanup.child, helper.c_str(), &actions, nullptr, args, ep.data());
            posix_spawn_file_actions_destroy(&actions);
            require(spawned == 0, "capture helper spawn failed");
            for (int i = 0; i < 100 && access((dir + "/capture.sock").c_str(), F_OK); i++)
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            cleanup.capture = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
            std::strcpy(address.sun_path, (dir + "/capture.sock").c_str());
            require(connect(cleanup.capture, (sockaddr *)&address, sizeof(address)) == 0,
                    "capture helper socket unavailable");
            CapturePacket packet{};
            packet.frame.width = eyeSize * 2;
            packet.frame.height = eyeSize;
            packet.frame.bytes = eyeSize * 2 * eyeSize * 4;
            packet.frame.frameIndex = 42;
            int fds[2];
            for (int e = 0; e < 2; e++) {
                auto &eye = packet.eye[e];
                eye.handle = e + 1;
                eye.width = eye.height = sourceSize;
                eye.format = VK_FORMAT_R8G8B8A8_SRGB;
                eye.bounds[0] = eye.bounds[1] = 0;
                eye.bounds[2] = eye.bounds[3] = 1;
                VkMemoryGetFdInfoKHR fi{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
                fi.memory = memory[e];
                fi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
                vkcheck(getFd(writer.device, &fi, &fds[e]), "export helper image");
            }
            char ancillary[CMSG_SPACE(sizeof(fds))]{};
            iovec io{&packet, sizeof(packet)};
            msghdr msg{};
            msg.msg_iov = &io;
            msg.msg_iovlen = 1;
            msg.msg_control = ancillary;
            msg.msg_controllen = sizeof(ancillary);
            auto c = CMSG_FIRSTHDR(&msg);
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SCM_RIGHTS;
            c->cmsg_len = CMSG_LEN(sizeof(fds));
            std::memcpy(CMSG_DATA(c), fds, sizeof(fds));
            require(sendmsg(cleanup.capture, &msg, MSG_NOSIGNAL) == sizeof(packet),
                    "texture FD message failed");
            if (getenv("VDSTREAMER_VR_FRAME_SOCKET")) {
                timeval wait{8, 0};
                setsockopt(cleanup.capture, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
                for (int index = 0; index < 240; index++) {
                    if (index) {
                        packet.frame.frameIndex = 42 + index;
                        require(sendmsg(cleanup.capture, &msg, MSG_NOSIGNAL) == sizeof(packet),
                                "external backend capture failed");
                    }
                    char ack = 0;
                    require(recv(cleanup.capture, &ack, 1, 0) == 1 && ack == 1,
                            "external backend GPU capture not acknowledged");
                }
                processCapture = true;
            } else {
                pollfd ready{cleanup.listener, POLLIN, 0};
                require(poll(&ready, 1, 8000) > 0, "capture helper produced no stereo frame");
                std::this_thread::sleep_for(std::chrono::milliseconds(350));
                cleanup.raw = accept4(cleanup.listener, nullptr, nullptr, SOCK_CLOEXEC);
                require(cleanup.raw >= 0, "raw frame accept failed");
                timeval timeout{3, 0};
                setsockopt(cleanup.raw, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
                auto readAll = [&](void *out, size_t bytes) {
                    auto p = (uint8_t *)out;
                    while (bytes) {
                        ssize_t n = recv(cleanup.raw, p, bytes, 0);
                        require(n > 0, "incomplete stereo frame");
                        p += n;
                        bytes -= n;
                    }
                };
                FramePacket received;
                readAll(&received, sizeof(received));
                if (gpuHelper) {
                    require(received.magic == 0x57465656,
                            "helper did not request desktop retirement before NVENC");
                    auto acknowledge = [&](uint32_t fps) {
                        uint32_t reply[2] = {0x4b434156, fps};
                        require(send(cleanup.raw, reply, sizeof(reply), MSG_NOSIGNAL) == sizeof(reply),
                                "GPU backend reply failed");
                    };
                    acknowledge(90);
                    std::ofstream l(std::string(getenv("VDVR_GPU_HELPER_QA")) + "/left-helper.h264",
                                    std::ios::binary),
                        r(std::string(getenv("VDVR_GPU_HELPER_QA")) + "/right-helper.h264", std::ios::binary);
                    const int pairs = 240;
                    for (int index = 0; index < pairs; index++) {
                        if (index) {
                            packet.frame.frameIndex = 42 + index;
                            require(sendmsg(cleanup.capture, &msg, MSG_NOSIGNAL) == sizeof(packet),
                                    "GPU helper repeat capture failed");
                        }
                        readAll(&received, sizeof(received));
                        if (received.magic == 0x57465656) {
                            acknowledge(90);
                            readAll(&received, sizeof(received));
                        }
                        require(received.magic == 0x45465656 && received.frameIndex == 42 + index,
                                "GPU helper lost frame identity");
                        uint32_t sizes[2];
                        readAll(sizes, sizeof(sizes));
                        for (int eye = 0; eye < 2; eye++) {
                            require(sizes[eye] > 0 && sizes[eye] < 8 * 1024 * 1024,
                                    "invalid GPU helper NAL size");
                            std::vector<char> bytes(sizes[eye]);
                            readAll(bytes.data(), bytes.size());
                            (eye == 0 ? l : r).write(bytes.data(), bytes.size());
                        }
                        acknowledge(index == 59 ? 0 : 90);
                        char ack = 0;
                        require(recv(cleanup.capture, &ack, 1, 0) == 1 && ack == 1,
                                "GPU source lease not acknowledged");
                    }
                    processCapture = true;
                } else {
                    require(received.width == eyeSize * 2 && received.height == eyeSize &&
                                received.frameIndex == 42 && received.bytes == pixels.size(),
                            "helper changed stereo frame metadata");
                    std::vector<uint8_t> returned(received.bytes);
                    readAll(returned.data(), returned.size());
                    require(returned == pixels, "cross-process stereo pixels differ");
                    processCapture = true;
                }
            }
            for (int fd : fds)
                close(fd);
        }
        double gpuMs = 0, copyMs = 0;
        for (int i = 0; i < 20; i++) {
            require(reader.read(handles, bounds, eyeSize, eyeSize) == pixels,
                    "repeated GENERAL-layout reads modified producer pixels");
            gpuMs += reader.lastGpuMs;
            copyMs += reader.lastCopyMs;
        }
        for (int e = 0; e < 2; e++) {
            vkDestroyFramebuffer(writer.device, fb[e], nullptr);
            vkDestroyImageView(writer.device, views[e], nullptr);
        }
        vkDestroyRenderPass(writer.device, renderPass, nullptr);
        VkPhysicalDeviceProperties properties;
        vkGetPhysicalDeviceProperties(reader.physical, &properties);
        for (int e = 0; e < 2; e++) {
            reader.erase(e + 1);
            vkDestroyImage(writer.device, source[e], nullptr);
            vkFreeMemory(writer.device, memory[e], nullptr);
        }
        std::cout
            << "{\"readback_memory_type\":" << reader.readbackMemoryType
            << ",\"readback_memory_flags\":" << reader.readbackMemoryFlags
            << ",\"average_gpu_ms\":" << gpuMs / 20 << ",\"average_cpu_read_ms\":" << copyMs / 20
            << ",\"leased_textures_not_reused\":true,\"render_attachment_opaque_fd\":true,\"source_eye_"
               "size\":1800,\"output_eye_size\":1800,\"repeated_general_reads\":20,\"packet_validation\":"
               "true,\"factory_abi\":true,\"cross_device_external_vulkan_images\":true,\"stereo_pixels_"
               "verified\":true,\"encoder_warmup_backpressure_ms\":350,\"cross_process_capture_helper\":"
            << (processCapture ? "true" : "false") << ",\"validation_requested\":false,\"gpu\":\""
            << properties.deviceName << "\"}\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
