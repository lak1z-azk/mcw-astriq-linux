#include "driver.cpp"
#include <future>
#include <fstream>
#include <iostream>
#include <filesystem>
#include <poll.h>
static void require(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
struct TestResources : vr::IVRIPCResourceManagerClient {
    uint64_t next = 100;
    int source = open("/dev/null", O_RDONLY | O_CLOEXEC);
    ~TestResources() {
        if (source >= 0)
            close(source);
    }
    bool NewSharedVulkanImage(uint32_t, uint32_t, uint32_t, bool, bool, bool, uint32_t, uint32_t, uint32_t,
                              uint32_t, vr::SharedTextureHandle_t *out) override {
        *out = next++;
        return true;
    }
    bool NewSharedVulkanBuffer(uint32_t, uint32_t, vr::SharedTextureHandle_t *) override { return false; }
    bool NewSharedVulkanSemaphore(bool, vr::SharedTextureHandle_t *) override { return false; }
    bool RefResource(vr::SharedTextureHandle_t handle, uint64_t *ipc) override {
        if (ipc)
            *ipc = handle;
        return true;
    }
    bool UnrefResource(vr::SharedTextureHandle_t) override { return true; }
    bool GetDmabufFormats(uint32_t *, uint32_t *) override { return false; }
    bool GetDmabufModifiers(vr::EVRApplicationType, uint32_t, uint32_t *, uint64_t *) override {
        return false;
    }
    bool ImportDmabuf(vr::EVRApplicationType, vr::DmabufAttributes_t *,
                      vr::SharedTextureHandle_t *) override {
        return false;
    }
    bool ReceiveSharedFd(uint64_t, int *out) override {
        *out = dup(source);
        return *out >= 0;
    }
};
struct TestLog : vr::IVRDriverLog {
    void Log(const char *) override {}
};
struct TestContext : vr::IVRDriverContext {
    TestResources resources;
    TestLog log;
    int unused = 0;
    void *GetGenericInterface(const char *name, vr::EVRInitError *error) override {
        if (error)
            *error = vr::VRInitError_None;
        if (!strcmp(name, vr::IVRIPCResourceManagerClient_Version))
            return &resources;
        if (!strcmp(name, vr::IVRDriverLog_Version))
            return &log;
        return &unused; // Init checks presence; all other interfaces are unused here.
    }
    vr::DriverHandle_t GetDriverHandle() override { return 1; }
};
struct Received {
    CapturePacket packet{};
    int fds = 0;
    bool valid = false;
};
int main(int argc, char **argv) {
    char pattern[] = "/tmp/vdvr-projection-XXXXXX";
    if (!mkdtemp(pattern))
        return 1;
    std::string dir = pattern;
    try {
        setenv("VDSTREAMER_VR_IPC_DIR", dir.c_str(), 1);
        int listener = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        require(listener >= 0, "listener");
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        strcpy(address.sun_path, (dir + "/capture.sock").c_str());
        require(bind(listener, (sockaddr *)&address, sizeof(address)) == 0 && listen(listener, 1) == 0,
                "bind capture fixture");
        std::promise<Received> promise;
        auto future = promise.get_future();
        std::jthread receiver([&] {
            Received result;
            pollfd ready{listener, POLLIN, 0};
            if (poll(&ready, 1, 3000) > 0) {
                int client = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
                if (client >= 0) {
                    timeval timeout{3, 0};
                    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
                    char ancillary[CMSG_SPACE(sizeof(int) * 2)]{};
                    iovec io{&result.packet, sizeof(result.packet)};
                    msghdr msg{};
                    msg.msg_iov = &io;
                    msg.msg_iovlen = 1;
                    msg.msg_control = ancillary;
                    msg.msg_controllen = sizeof(ancillary);
                    auto n = recvmsg(client, &msg, MSG_CMSG_CLOEXEC);
                    result.valid = n == sizeof(result.packet);
                    for (auto c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c))
                        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                            auto count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                            auto fds = (int *)CMSG_DATA(c);
                            for (size_t i = 0; i < count; i++) {
                                close(fds[i]);
                                result.fds++;
                            }
                        }
                    char ack = 1;
                    send(client, &ack, 1, MSG_NOSIGNAL);
                    close(client);
                }
            }
            promise.set_value(result);
        });
        TestContext context;
        require(vr::InitServerDriverContext(&context) == vr::VRInitError_None, "driver context");
        TrackingPacket input{};
        input.magic = 0x52564456;
        input.version = 1;
        input.frameIndex = 197;
        input.width = input.height = 1200;
        input.fps = 120;
        input.ipd = .0715f;
        input.floor = 1.1f;
        const float fov[8] = {1.1106f, 1.1918f, 1.1504f, 1.f, 1.1106f, 1.1918f, 1.f, 1.1504f};
        std::copy(fov, fov + 8, input.fov);
        float angle = .27f;
        input.head.q[1] = std::sin(angle / 2);
        input.head.q[3] = std::cos(angle / 2);
        input.left.q[3] = input.right.q[3] = 1;
        input.head.p[0] = .2f;
        input.head.p[1] = .3f;
        input.head.p[2] = -.4f;
        input.head.tracked = 1;
        State state;
        state.set(input);
        Received captured;
        {
            DirectMode direct(state);
            vr::IVRDriverDirectModeComponent::SwapTextureSetDesc_t desc{1800, 1800,
                                                                        uint32_t(VK_FORMAT_R8G8B8A8_SRGB), 1};
            vr::IVRDriverDirectModeComponent::SwapTextureSet_t left{}, right{};
            direct.CreateSwapTextureSet(42, &desc, &left);
            direct.CreateSwapTextureSet(42, &desc, &right);
            require(left.rSharedTextureHandles[0] && right.rSharedTextureHandles[0], "mock eye resources");
            vr::IVRDriverDirectModeComponent::SubmitLayerPerEye_t layer[2]{};
            for (int e = 0; e < 2; e++) {
                layer[e].hTexture = e ? right.rSharedTextureHandles[0] : left.rSharedTextureHandles[0];
                layer[e].bounds = {0, 0, 1, 1};
                layer[e].mHmdPose = {{{std::cos(angle), 0, std::sin(angle), input.head.p[0]},
                                      {0, 1, 0, input.head.p[1] + input.floor},
                                      {-std::sin(angle), 0, std::cos(angle), input.head.p[2]}}};
            }
            // Production Present has a deferred frame. Two calls exercise that exact path,
            // including slot leases and the real SCM_RIGHTS packet sender; no GPU is used.
            direct.SubmitLayer(layer);
            direct.Present(0);
            direct.SubmitLayer(layer);
            direct.Present(0);
            require(future.wait_for(std::chrono::seconds(4)) == std::future_status::ready,
                    "capture fixture timeout");
            captured = future.get();
        }
        receiver.join();
        close(listener);
        vr::CleanupDriverContext();
        std::filesystem::remove_all(dir);
        unsetenv("VDSTREAMER_VR_IPC_DIR");
        require(captured.valid && captured.fds == 2, "production capture packet or FD transport failed");
        if (argc > 1) {
            std::filesystem::path fixture = argv[1];
            std::filesystem::create_directories(fixture.parent_path());
            std::ofstream out(fixture, std::ios::binary);
            out.write((const char *)&captured.packet.frame, sizeof(FramePacket));
        }
        const auto &frame = captured.packet.frame;
        for (int i = 0; i < 8; i++)
            require(std::abs(frame.fov[i] - input.fov[i]) < 1e-6,
                    "production Present dropped asymmetric headset FOV from frame metadata");
        require(std::abs(frame.ipd - input.ipd) < 1e-6, "production Present replaced actual headset IPD");
        require(frame.frameIndex == input.frameIndex, "tracking frame index lost");
        for (int i = 0; i < 4; i++)
            require(std::abs(frame.q[i] - input.head.q[i]) < 1e-6, "render orientation lost");
        for (int i = 0; i < 3; i++)
            require(std::abs(frame.p[i] - (input.head.p[i] + (i == 1 ? input.floor : 0))) < 1e-6,
                    "stage render position changed");
        require(frame.width == 3600 && frame.height == 1800 && frame.bytes == 3600u * 1800 * 4,
                "render dimensions changed");
        std::cout << "{\"production_directmode_present_executed\":true,\"real_seqpacket_sender_executed\":"
                     "true,\"asymmetric_headset_fov_preserved\":true,\"nondefault_ipd_preserved\":true,"
                     "\"render_pose_and_tracking_index_preserved\":true,\"deferred_frame_path_exercised\":"
                     "true,\"physical_headset_used\":false,\"steamvr_started\":false,\"gpu_used\":false}\n";
        return 0;
    } catch (const std::exception &error) {
        std::filesystem::remove_all(dir);
        std::cerr << error.what() << "\n";
        return 1;
    }
}
