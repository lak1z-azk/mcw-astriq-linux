#include "bridge_protocol.h"
#include "vulkan_readback.h"
#include "gpu_encoder.h"
#include "gpu_transport.h"
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <signal.h>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <iostream>
#include <atomic>
class FrameSender {
    std::mutex mutex;
    std::condition_variable cv;
    std::thread thread;
    bool stopping = false, pending = false;
    FramePacket header;
    std::vector<uint8_t> pixels;
    int socketFd = -1;
    bool connectBackend() {
        socketFd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (socketFd < 0)
            return false;
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        auto path = bridge_directory() + "/frames.sock";
        if (path.size() >= sizeof(address.sun_path)) {
            close(socketFd);
            socketFd = -1;
            return false;
        }
        std::strcpy(address.sun_path, path.c_str());
        // Allow bounded encoder warmup; pending raw frames remain latest-only.
        timeval timeout{5, 0};
        setsockopt(socketFd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        if (connect(socketFd, (sockaddr *)&address, sizeof(address)) < 0) {
            close(socketFd);
            socketFd = -1;
            return false;
        }
        ucred peer{};
        socklen_t n = sizeof(peer);
        if (getsockopt(socketFd, SOL_SOCKET, SO_PEERCRED, &peer, &n) < 0 || peer.uid != getuid()) {
            close(socketFd);
            socketFd = -1;
            return false;
        }
        return true;
    }
    bool sendAll(const void *data, size_t n) {
        auto p = (const uint8_t *)data;
        while (n) {
            auto r = send(socketFd, p, n, MSG_NOSIGNAL);
            if (r <= 0)
                return false;
            p += r;
            n -= r;
        }
        return true;
    }
    void run() {
        for (;;) {
            FramePacket h;
            std::vector<uint8_t> p;
            {
                std::unique_lock l(mutex);
                cv.wait(l, [&] { return stopping || pending; });
                if (stopping)
                    return;
                h = header;
                p.swap(pixels);
                pending = false;
            }
            if (socketFd < 0 && !connectBackend())
                continue;
            if (!sendAll(&h, sizeof(h)) || !sendAll(p.data(), p.size())) {
                close(socketFd);
                socketFd = -1;
            }
        }
    }

  public:
    FrameSender() {
        thread = std::thread([this] { run(); });
    }
    ~FrameSender() {
        {
            std::lock_guard l(mutex);
            stopping = true;
        }
        cv.notify_all();
        if (thread.joinable())
            thread.join();
        if (socketFd >= 0)
            close(socketFd);
    }
    void submit(FramePacket h, std::vector<uint8_t> p) {
        {
            std::lock_guard l(mutex);
            header = h;
            pixels = std::move(p);
            pending = true;
        }
        cv.notify_one();
    }
};

static volatile sig_atomic_t stopping = 0;
static void stop(int) { stopping = 1; }
int main() {
    signal(SIGTERM, stop);
    signal(SIGINT, stop);
    std::string path = bridge_directory() + "/capture.sock";
    int server = -1;
    try {
        auto dir = bridge_directory();
        struct stat st{};
        if (lstat(dir.c_str(), &st) || !S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 077))
            throw std::runtime_error("Private capture directory is invalid");
        if (path.size() >= sizeof(sockaddr_un::sun_path))
            throw std::runtime_error("Capture path too long");
        server = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        if (server < 0)
            throw std::runtime_error("Capture socket failed");
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        std::strcpy(address.sun_path, path.c_str());
        unlink(path.c_str());
        if (bind(server, (sockaddr *)&address, sizeof(address)) || listen(server, 1))
            throw std::runtime_error("Capture listener failed");
        chmod(path.c_str(), 0600);
        FrameSender sender;
        std::cout << "Host Vulkan capture helper ready" << std::endl;
        while (!stopping) {
            pollfd p{server, POLLIN, 0};
            if (poll(&p, 1, 200) <= 0)
                continue;
            int client = accept4(server, nullptr, nullptr, SOCK_CLOEXEC);
            if (client < 0)
                continue;
            ucred peer{};
            socklen_t len = sizeof(peer);
            if (getsockopt(client, SOL_SOCKET, SO_PEERCRED, &peer, &len) || peer.uid != getuid()) {
                close(client);
                continue;
            }
            std::unique_ptr<VulkanReadback> gpu;
            std::unique_ptr<GpuEncoder> encoder;
            GpuTransport transport;
            bool encodingActive = false;
            uint32_t rate = 0;
            uint64_t captures = 0;
            double gpuMs = 0, copyMs = 0;
            while (!stopping) {
                pollfd ready{client, POLLIN, 0};
                if (poll(&ready, 1, 200) <= 0)
                    continue;
                CapturePacket packet{};
                char ancillary[CMSG_SPACE(sizeof(int) * 2)]{};
                iovec io{&packet, sizeof(packet)};
                msghdr msg{};
                msg.msg_iov = &io;
                msg.msg_iovlen = 1;
                msg.msg_control = ancillary;
                msg.msg_controllen = sizeof(ancillary);
                ssize_t n = recvmsg(client, &msg, MSG_CMSG_CLOEXEC);
                if (n <= 0)
                    break;
                int fds[2] = {-1, -1};
                size_t found = 0;
                for (auto c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c))
                    if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                        size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                        auto values = (int *)CMSG_DATA(c);
                        for (size_t i = 0; i < count; i++) {
                            if (found < 2)
                                fds[found++] = values[i];
                            else
                                close(values[i]);
                        }
                    }
                bool gpuReadPending = false;
                try {
                    if (n != sizeof(packet) || msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC) || found != 2 ||
                        packet.frame.magic != 0x52465656 || packet.frame.version != 1 ||
                        packet.frame.width < 128 || (packet.frame.width & 1) || packet.frame.width > 8192 ||
                        packet.frame.height < 64 || packet.frame.height > 4096 ||
                        packet.frame.bytes != uint64_t(packet.frame.width) * packet.frame.height * 4 ||
                        packet.frame.bytes > 64 * 1024 * 1024)
                        throw std::runtime_error("Invalid capture packet");
                    if (!gpu || gpu->images.size() > 12) {
                        encoder.reset();
                        gpu = std::make_unique<VulkanReadback>();
                        encodingActive = false;
                    }
                    uint64_t handles[2];
                    float bounds[2][4];
                    for (int e = 0; e < 2; e++) {
                        auto &image = packet.eye[e];
                        handles[e] = image.handle;
                        if (image.width < 1 || image.width > 16384 || image.height < 1 ||
                            image.height > 16384)
                            throw std::runtime_error("Invalid SteamVR image size");
                        std::copy(image.bounds, image.bounds + 4, bounds[e]);
                        if (!gpu->images.count(image.handle)) {
                            int fd = fds[e];
                            fds[e] = -1;
                            gpu->importImage(image.handle, fd, image.width, image.height,
                                             (VkFormat)image.format);
                        }
                    }
                    VkPhysicalDeviceProperties properties;
                    vkGetPhysicalDeviceProperties(gpu->physical, &properties);
                    const char *option = getenv("VDSTREAMER_VR_GPU_ENCODING");
                    bool direct = properties.vendorID == 0x10de && (!option || std::string(option) != "0");
                    // Diagnostics: one-shot dump of the raw SteamVR eye images when
                    // <ipc>/../logs/vr-snapshot.request exists.
                    {
                        auto dir = bridge_directory();
                        auto logs = dir.substr(0, dir.rfind('/')) + "/logs/";
                        auto req = logs + "vr-snapshot.request";
                        if (access(req.c_str(), F_OK) == 0) {
                            unlink(req.c_str());
                            auto px = gpu->read(handles, bounds, packet.frame.width / 2, packet.frame.height);
                            FILE *f = fopen((logs + "vr-snapshot.ppm").c_str(), "wb");
                            if (f) {
                                fprintf(f, "P6\n%u %u\n255\n", gpu->width, gpu->height);
                                bool bgr = gpu->images.at(handles[0]).format == VK_FORMAT_B8G8R8A8_UNORM ||
                                           gpu->images.at(handles[0]).format == VK_FORMAT_B8G8R8A8_SRGB;
                                for (size_t i = 0; i < px.size(); i += 4) {
                                    unsigned char rgb[3] = {px[i + (bgr ? 2 : 0)], px[i + 1],
                                                            px[i + (bgr ? 0 : 2)]};
                                    fwrite(rgb, 1, 3, f);
                                }
                                fclose(f);
                            }
                            std::cout << "VR snapshot written: " << gpu->width << "x" << gpu->height
                                      << " bounds L " << bounds[0][0] << "," << bounds[0][1] << ","
                                      << bounds[0][2] << "," << bounds[0][3] << " R " << bounds[1][0] << ","
                                      << bounds[1][1] << "," << bounds[1][2] << "," << bounds[1][3]
                                      << " format " << packet.eye[0].format << std::endl;
                        }
                    }
                    if (direct) {
                        if (!encodingActive) {
                            rate = transport.prepare(packet.frame);
                            encodingActive = rate > 0;
                            if (encodingActive && encoder)
                                encoder->forceNextIdr();
                        }
                        if (encodingActive) {
                            if (!encoder) {
                                encoder = std::make_unique<GpuEncoder>(
                                    *gpu, ((packet.frame.width / 2 * 2 / 3) & ~1),
                                    ((packet.frame.height * 2 / 3) & ~1), rate);
                                std::cout << "GPU direct NVENC ready: no CPU pixel readback, " << rate
                                          << " FPS" << std::endl;
                            }
                            gpuReadPending = true;
                            auto pair =
                                encoder->encode(handles, bounds, packet.frame.width / 2, packet.frame.height,
                                                packet.frame.fov, packet.frame.q);
                            gpuReadPending = false;
                            gpuMs += encoder->gpuMs;
                            copyMs += encoder->encodeMs;
                            encodingActive = transport.sendPair(packet.frame, pair) > 0;
                            if (transport.keyframeRequested)
                                encoder->forceNextIdr();
                            if (++captures % 300 == 0) {
                                std::cout << "VR GPU timings: preprocess " << gpuMs / 300 << " ms, NVENC "
                                          << copyMs / 300 << " ms, CPU pixel copies 0, writer waits "
                                          << VulkanReadback::writerWaits << ", writer timeouts "
                                          << VulkanReadback::writerTimeouts << std::endl;
                                gpuMs = copyMs = 0;
                            }
                        }
                    } else {
                        gpuReadPending = true;
                        auto pixels = gpu->read(handles, bounds, packet.frame.width / 2, packet.frame.height);
                        gpuReadPending = false;
                        sender.submit(packet.frame, std::move(pixels));
                        gpuMs += gpu->lastGpuMs;
                        copyMs += gpu->lastCopyMs;
                        if (++captures % 300 == 0) {
                            std::cout << "VR capture timings: GPU " << gpuMs / 300 << " ms, CPU read "
                                      << copyMs / 300 << " ms, memory flags " << gpu->readbackMemoryFlags
                                      << std::endl;
                            gpuMs = copyMs = 0;
                        }
                    }
                } catch (const std::exception &e) {
                    std::cerr << "Capture: " << e.what() << std::endl;
                    for (int fd : fds)
                        if (fd >= 0)
                            close(fd);
                    // Never acknowledge failed GPU work or let the driver reuse its inputs.
                    // Destroying the GPU context drains outstanding commands before shutdown.
                    encoder.reset();
                    gpu.reset();
                    // A backend disconnect after completed GPU work is safe to acknowledge.
                    // Unknown/incomplete GPU work retains the original quarantine behavior.
                    if (!gpuReadPending) {
                        char drained = 2;
                        send(client, &drained, 1, MSG_NOSIGNAL);
                    }
                    stopping = 1;
                    break;
                }
                for (int fd : fds)
                    if (fd >= 0)
                        close(fd);
                char ack = 1;
                if (send(client, &ack, 1, MSG_NOSIGNAL) != 1)
                    break;
            }
            close(client);
        }
        close(server);
        unlink(path.c_str());
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << std::endl;
        if (server >= 0)
            close(server);
        unlink(path.c_str());
        return 1;
    }
}
