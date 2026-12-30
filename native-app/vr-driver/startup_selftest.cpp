#include "driver.cpp"
#include <iostream>
#include <filesystem>
#include <stdexcept>
static void require(bool ok, const char *why) {
    if (!ok)
        throw std::runtime_error(why);
}
struct TestHost : vr::IVRServerDriverHost {
    int devices = 0;
    bool TrackedDeviceAdded(const char *, vr::ETrackedDeviceClass kind,
                            vr::ITrackedDeviceServerDriver *device) override {
        auto pose = device->GetPose();
        require(pose.deviceIsConnected && pose.poseIsValid, "registration used fabricated/untracked pose");
        require((devices == 0) == (kind == vr::TrackedDeviceClass_HMD), "registration order");
        ++devices;
        return true;
    }
    void TrackedDevicePoseUpdated(uint32_t, const vr::DriverPose_t &, uint32_t) override {}
    void VsyncEvent(double) override {}
    void VendorSpecificEvent(uint32_t, vr::EVREventType, const vr::VREvent_Data_t &, double) override {}
    bool IsExiting() override { return false; }
    bool PollNextEvent(vr::VREvent_t *, uint32_t) override { return false; }
    void GetRawTrackedDevicePoses(float, vr::TrackedDevicePose_t *, uint32_t) override {}
    void RequestRestart(const char *, const char *, const char *, const char *) override {
        throw std::runtime_error("driver requested restart");
    }
    uint32_t GetFrameTimings(vr::Compositor_FrameTiming *, uint32_t) override { return 0; }
    void SetDisplayEyeToHead(uint32_t, const vr::HmdMatrix34_t &, const vr::HmdMatrix34_t &) override {}
    void SetDisplayProjectionRaw(uint32_t, const vr::HmdRect2_t &, const vr::HmdRect2_t &) override {}
    void SetRecommendedRenderTargetSize(uint32_t, uint32_t, uint32_t) override {}
};
struct TestLog : vr::IVRDriverLog {
    void Log(const char *) override {}
};
struct TestContext : vr::IVRDriverContext {
    TestHost host;
    TestLog log;
    int unused = 0;
    void *GetGenericInterface(const char *name, vr::EVRInitError *error) override {
        if (error)
            *error = vr::VRInitError_None;
        if (!std::strcmp(name, vr::IVRServerDriverHost_Version))
            return &host;
        if (!std::strcmp(name, vr::IVRDriverLog_Version))
            return &log;
        // Init only checks these interfaces for presence. The mock deliberately
        // does not activate devices or invoke properties/GPU/display APIs.
        return &unused;
    }
    vr::DriverHandle_t GetDriverHandle() override { return 1; }
};
int main() {
    try {
        char pattern[] = "/tmp/vdvr-startup-XXXXXX";
        require(mkdtemp(pattern) != nullptr, "temporary directory");
        std::string dir = pattern;
        setenv("VDSTREAMER_VR_IPC_DIR", dir.c_str(), 1);
        int control = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        require(control >= 0, "control socket");
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        std::strcpy(address.sun_path, (dir + "/control.sock").c_str());
        require(bind(control, (sockaddr *)&address, sizeof(address)) == 0, "control bind");
        timeval timeout{3, 0};
        setsockopt(control, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        std::atomic<bool> ready{false}, sent{false};
        std::thread headset([&] {
            uint32_t heartbeat[3]{};
            if (recv(control, heartbeat, sizeof(heartbeat), 0) != sizeof(heartbeat) ||
                heartbeat[0] != 0x54434456)
                return;
            ready = true;
            sockaddr_un peer{};
            peer.sun_family = AF_UNIX;
            std::strcpy(peer.sun_path, (dir + "/tracking.sock").c_str());
            TrackingPacket t{};
            t.magic = 0x52564456;
            t.version = 1;
            t.frameIndex = 42;
            t.width = t.height = 1200;
            t.fps = 120;
            t.ipd = .063f;
            t.floor = 1.25f;
            t.head.q[3] = t.left.q[3] = t.right.q[3] = 1;
            std::fill(t.fov, t.fov + 8, 1);
            // A well-formed but untracked sample cannot register the headset.
            sendto(control, &t, sizeof(t), 0, (sockaddr *)&peer, sizeof(peer));
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            t.head.tracked = t.left.tracked = t.right.tracked = 1;
            CapabilitiesPacket caps;
            caps.headsetType = 1000;
            sendto(control, &caps, sizeof(caps), 0, (sockaddr *)&peer, sizeof(peer));
            sent = sendto(control, &t, sizeof(t), 0, (sockaddr *)&peer, sizeof(peer)) == sizeof(t);
        });
        TestContext context;
        Provider tested;
        auto result = tested.Init(&context);
        headset.join();
        require(result == vr::VRInitError_None && ready && sent, "startup tracking handshake");
        require(context.host.devices == 3, "Init returned before real HMD/controllers were registered");
        tested.Cleanup();
        // Reusing the same provider must not register a stale sample from the first session.
        context.host.devices = 0;
        auto disconnected = tested.Init(&context);
        require(disconnected == vr::VRInitError_Driver_WirelessHmdNotConnected && context.host.devices == 0,
                "stale tracking registered a phantom headset");
        close(control);
        std::filesystem::remove_all(dir);
        unsetenv("VDSTREAMER_VR_IPC_DIR");
        int checked = 0;
        for (int hz : {72, 80, 90, 120, 144}) {
            FramePacer clock;
            double now = 10, first = clock.next(now, hz), deadline = first;
            for (int frame = 1; frame < 600; frame++) {
                now = deadline + .0005 + (frame % 4) * .0002;
                deadline = clock.next(now, hz);
                require(std::abs(deadline - (first + double(frame) / hz)) < 1e-8,
                        "frame clock accumulated render overhead");
                ++checked;
            }
            now = deadline + .25;
            auto resumed = clock.next(now, hz);
            require(resumed > now && resumed - now <= 1.0 / hz + 1e-8, "stall created catch-up burst");
            auto throttled = clock.next(resumed + .001, hz, 2);
            require(throttled >= resumed + 3.0 / hz - 1e-8, "compositor throttle ignored");
        }
        std::cout << "{\"actual_provider_init_executed\":true,\"ready_heartbeat_precedes_tracking\":true,"
                     "\"hmd_registered_before_init_success\":true,\"no_stale_or_phantom_hmd\":true,\"pacing_"
                     "frames_checked\":"
                  << checked
                  << ",\"render_overhead_drift\":false,\"steamvr_started\":false,\"physical_headset_used\":"
                     "false}\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
