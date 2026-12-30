#pragma once
#include <cstdint>
#include <cmath>
#include <chrono>
#include <string>
#include <unistd.h>
#include <cstdlib>
#include <filesystem>
#include <dlfcn.h>
#pragma pack(push, 1)
struct PosePacket {
    float q[4], p[3], v[3], w[3];
    uint32_t tracked;
};
struct TrackingPacket {
    uint32_t magic, version;
    int32_t frameIndex, width, height, fps;
    float ipd, floor;
    float fov[8];
    PosePacket head, left, right;
    uint32_t buttons, touches;
    float axes[8]; // triggers, grips, left/right sticks
    uint32_t mounted;
};
struct CapabilitiesPacket {
    uint32_t magic = 0x49444456, version = 1, headsetType = 320;
};
struct HapticPacket {
    uint32_t magic = 0x50484456, version = 1, hand = 0;
    float duration = 0, frequency = 0, amplitude = 0;
};
struct FramePacket {
    uint32_t magic = 0x52465656, version = 1;
    int32_t width = 0, height = 0, frameIndex = 0;
    uint32_t bytes = 0;
    float q[4] = {0, 0, 0, 1}, p[3] = {0, 0, 0}, ipd = .063f;
    float fov[8] = {1, 1, 1, 1, 1, 1, 1, 1};
};
struct TextureInfo {
    uint64_t handle;
    uint32_t width, height, format;
    float bounds[4];
};
struct CapturePacket {
    FramePacket frame;
    TextureInfo eye[2];
};
#pragma pack(pop)
static_assert(sizeof(TrackingPacket) == 276);
static_assert(sizeof(CapabilitiesPacket) == 12);
static_assert(sizeof(HapticPacket) == 24);
static_assert(sizeof(FramePacket) == 88);
static_assert(sizeof(CapturePacket) == 160);
inline double now_seconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline std::string bridge_directory() {
    if (const char *override = getenv("VDSTREAMER_VR_IPC_DIR"))
        return override;
    // Steam's pressure-vessel runtime hides arbitrary XDG_RUNTIME_DIR
    // children. The installed driver and this sibling IPC directory share
    // the same visible home/data mount in both processes.
    Dl_info info{};
    if (dladdr(reinterpret_cast<void *>(&bridge_directory), &info) && info.dli_fname) {
        auto p = std::filesystem::path(info.dli_fname).parent_path();
        for (int i = 0; i < 3; i++)
            p = p.parent_path();
        if (p.filename() == "openvr-driver")
            return (p.parent_path() / "ipc").string();
    }
    const char *data = getenv("XDG_DATA_HOME");
    const char *home = getenv("HOME");
    return (data && data[0] == '/' ? std::string(data) : std::string(home ? home : "") + "/.local/share") +
           "/vdstreamer/ipc";
}

inline bool valid_tracking(const TrackingPacket &t) {
    if (!std::isfinite(t.floor) || std::abs(t.floor) > 10)
        return false;
    if (t.magic != 0x52564456 || t.version != 1 || t.width < 64 || t.width > 4096 || t.height < 64 ||
        t.height > 4096 || t.fps < 30 || t.fps > 144 || !std::isfinite(t.ipd) || t.ipd < .04f || t.ipd > .09f)
        return false;
    const PosePacket *poses[] = {&t.head, &t.left, &t.right};
    for (auto pose : poses) {
        for (float x : pose->q)
            if (!std::isfinite(x))
                return false;
        for (float x : pose->p)
            if (!std::isfinite(x) || std::abs(x) > 10000)
                return false;
        for (float x : pose->v)
            if (!std::isfinite(x))
                return false;
        for (float x : pose->w)
            if (!std::isfinite(x))
                return false;
        float norm = 0;
        for (float x : pose->q)
            norm += x * x;
        if (pose->tracked && (norm < .8f || norm > 1.2f))
            return false;
    }
    for (float x : t.fov)
        if (!std::isfinite(x) || x <= 0 || x > 10)
            return false;
    for (float x : t.axes)
        if (!std::isfinite(x) || std::abs(x) > 1.01f)
            return false;
    return true;
}
