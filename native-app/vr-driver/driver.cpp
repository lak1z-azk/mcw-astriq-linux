#include "openvr_driver.h"
#include "bridge_protocol.h"
#include "texture_leases.h"
#include "controller_profile.h"
#include "pose_math.h"
#include "frame_pacer.h"
#include <vulkan/vulkan_core.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <deque>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>
#include <memory>
#include <algorithm>
#include <stdexcept>
#include <array>
#include <set>

static void log_message(const std::string &s) {
    if (vr::VRDriverLog())
        vr::VRDriverLog()->Log(("[VD Linux] " + s).c_str());
}
struct State {
    std::atomic<uint32_t> headsetType{320};
    struct Sample {
        TrackingPacket t;
        double received;
    };
    std::mutex mutex;
    TrackingPacket packet{};
    double received = 0;
    std::deque<Sample> history;
    void reset() {
        std::lock_guard l(mutex);
        packet = {};
        received = 0;
        history.clear();
        headsetType = 320;
    }
    TrackingPacket get() {
        std::lock_guard l(mutex);
        return packet;
    }
    bool fresh() {
        std::lock_guard l(mutex);
        return received > 0 && now_seconds() - received < 1;
    }
    void set(const TrackingPacket &t) {
        std::lock_guard l(mutex);
        packet = t;
        received = now_seconds();
        history.push_back({t, received});
        while (history.size() > 512)
            history.pop_front();
    }
};
static vr::HmdQuaternion_t quaternion(const float *q) { return {q[3], q[0], q[1], q[2]}; }
static vr::DriverPose_t driver_pose(const PosePacket &p, bool connected, float floor) {
    vr::DriverPose_t out{};
    out.qWorldFromDriverRotation.w = 1;
    out.qDriverFromHeadRotation.w = 1;
    out.qRotation = quaternion(p.q);
    out.result =
        connected && p.tracked ? vr::TrackingResult_Running_OK : vr::TrackingResult_Running_OutOfRange;
    out.poseIsValid = connected && p.tracked;
    out.deviceIsConnected = connected;
    // Constant identity world-from-driver: a per-pose world transform makes SteamVR
    // treat the tracking origin as changing. Floor goes into the position instead.
    for (int i = 0; i < 3; i++) {
        out.vecPosition[i] = p.p[i] + (i == 1 ? floor : 0.f);
        out.vecVelocity[i] = p.v[i];
        out.vecAngularVelocity[i] = p.w[i];
    }
    return out;
}
static std::array<float, 4> matrix_quaternion(const vr::HmdMatrix34_t &m) {
    float x, y, z, w;
    float tr = m.m[0][0] + m.m[1][1] + m.m[2][2];
    if (tr > 0) {
        float s = std::sqrt(tr + 1) * 2;
        w = .25f * s;
        x = (m.m[2][1] - m.m[1][2]) / s;
        y = (m.m[0][2] - m.m[2][0]) / s;
        z = (m.m[1][0] - m.m[0][1]) / s;
    } else if (m.m[0][0] > m.m[1][1] && m.m[0][0] > m.m[2][2]) {
        float s = std::sqrt(1 + m.m[0][0] - m.m[1][1] - m.m[2][2]) * 2;
        w = (m.m[2][1] - m.m[1][2]) / s;
        x = .25f * s;
        y = (m.m[0][1] + m.m[1][0]) / s;
        z = (m.m[0][2] + m.m[2][0]) / s;
    } else if (m.m[1][1] > m.m[2][2]) {
        float s = std::sqrt(1 + m.m[1][1] - m.m[0][0] - m.m[2][2]) * 2;
        w = (m.m[0][2] - m.m[2][0]) / s;
        x = (m.m[0][1] + m.m[1][0]) / s;
        y = .25f * s;
        z = (m.m[1][2] + m.m[2][1]) / s;
    } else {
        float s = std::sqrt(1 + m.m[2][2] - m.m[0][0] - m.m[1][1]) * 2;
        w = (m.m[1][0] - m.m[0][1]) / s;
        x = (m.m[0][2] + m.m[2][0]) / s;
        y = (m.m[1][2] + m.m[2][1]) / s;
        z = .25f * s;
    }
    float n = std::sqrt(x * x + y * y + z * z + w * w);
    if (!std::isfinite(n) || n < .5f)
        throw std::runtime_error("Invalid SteamVR render pose");
    return {x / n, y / n, z / n, w / n};
}
class CaptureSender {
    struct Job {
        CapturePacket packet{};
        int fds[2]{-1, -1};
    };
    std::mutex mutex;
    std::condition_variable cv;
    std::thread thread;
    bool stopping = false, pending = false, failed = false;
    Job job;
    int socketFd = -1;
    TextureLeases leases;
    void releaseJob(Job &j) {
        leases.release(j.packet.eye[0].handle, j.packet.eye[1].handle);
        closeFds(j);
    }
    static void closeFds(Job &j) {
        for (int &fd : j.fds)
            if (fd >= 0) {
                close(fd);
                fd = -1;
            }
    }
    bool connectHelper() {
        socketFd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        if (socketFd < 0)
            return false;
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        auto path = bridge_directory() + "/capture.sock";
        if (path.size() >= sizeof(address.sun_path)) {
            close(socketFd);
            socketFd = -1;
            return false;
        }
        std::strcpy(address.sun_path, path.c_str());
        timeval timeout{5, 0};
        setsockopt(socketFd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        setsockopt(socketFd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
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
    int sendJob(Job &j) {
        char control[CMSG_SPACE(sizeof(j.fds))]{};
        iovec io{&j.packet, sizeof(j.packet)};
        msghdr message{};
        message.msg_iov = &io;
        message.msg_iovlen = 1;
        message.msg_control = control;
        message.msg_controllen = sizeof(control);
        auto c = CMSG_FIRSTHDR(&message);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(j.fds));
        std::memcpy(CMSG_DATA(c), j.fds, sizeof(j.fds));
        auto sent = sendmsg(socketFd, &message, MSG_NOSIGNAL);
        if (sent < 0)
            return 0; // seqpacket is atomic: no GPU work was submitted
        if (sent != sizeof(j.packet))
            return -1;
        char ack = 0;
        if (recv(socketFd, &ack, 1, 0) != 1)
            return -1;
        return ack == 1 ? 1 : ack == 2 ? 2 : -1;
    }
    void run() {
        for (;;) {
            Job next;
            {
                std::unique_lock l(mutex);
                cv.wait(l, [&] { return stopping || pending; });
                if (stopping)
                    return;
                next = job;
                job.fds[0] = job.fds[1] = -1;
                pending = false;
            }
            if (socketFd < 0 && !connectHelper()) {
                releaseJob(next);
                continue;
            }
            int outcome = sendJob(next);
            if (outcome == 0 || outcome == 2) {
                close(socketFd);
                socketFd = -1;
                releaseJob(next);
                continue;
            }
            if (outcome < 0) {
                close(socketFd);
                socketFd = -1;
                // An ACK timeout does not prove the helper GPU has stopped reading.
                // Keep this texture lease until driver shutdown; never reuse it.
                {
                    std::lock_guard l(mutex);
                    failed = true;
                    if (pending) {
                        releaseJob(job);
                        pending = false;
                    }
                }
                closeFds(next);
                log_message("Capture helper lost acknowledgement; capture stopped until restart");
                return;
            }
            releaseJob(next);
        }
    }

  public:
    CaptureSender() {
        thread = std::thread([this] { run(); });
    }
    ~CaptureSender() { stop(); }
    void stop() {
        {
            std::lock_guard l(mutex);
            stopping = true;
            if (pending) {
                releaseJob(job);
                pending = false;
            }
        }
        cv.notify_all();
        if (thread.joinable())
            thread.join();
        if (socketFd >= 0) {
            close(socketFd);
            socketFd = -1;
        }
    }
    uint32_t next(const uint64_t (&handles)[3], uint32_t preferred) {
        return leases.next(handles, preferred);
    }
    void hold(uint64_t a, uint64_t b) { leases.retain(a, b); }
    void unhold(uint64_t a, uint64_t b) { leases.release(a, b); }
    void submit(const CapturePacket &packet, const int source[2]) {
        Job next;
        next.packet = packet;
        next.fds[0] = dup(source[0]);
        next.fds[1] = dup(source[1]);
        if (next.fds[0] < 0 || next.fds[1] < 0) {
            closeFds(next);
            return;
        }
        leases.retain(packet.eye[0].handle, packet.eye[1].handle);
        {
            std::lock_guard l(mutex);
            if (stopping || failed) {
                releaseJob(next);
                return;
            }
            if (pending)
                releaseJob(job);
            job = next;
            pending = true;
        }
        cv.notify_one();
    }
};

class DirectMode : public vr::IVRDriverDirectModeComponent {
    struct Set {
        uint32_t pid, w, h, format, index = 0;
        uint64_t handles[3]{};
        int fds[3]{-1, -1, -1};
    };
    State &state;
    std::recursive_mutex mutex;
    std::map<uint64_t, std::shared_ptr<Set>> sets;
    CaptureSender sender;
    // NVIDIA hands out opaque FDs with no implicit write fence, so a frame is sent to the
    // encoder one Present later, after SteamVR has moved on. Its slots stay leased meanwhile.
    // ponytail: one-frame delay (~1 refresh of latency); replace with a real GPU fence if SteamVR exposes
    // one.
    struct Deferred {
        CapturePacket packet;
        int fds[2];
        bool valid = false;
    } deferred;
    void dropDeferred() {
        if (deferred.valid) {
            sender.unhold(deferred.packet.eye[0].handle, deferred.packet.eye[1].handle);
            deferred.valid = false;
        }
    }
    void flushDeferred() {
        if (deferred.valid) {
            sender.submit(deferred.packet, deferred.fds);
            dropDeferred();
        }
    }
    SubmitLayerPerEye_t layer[2]{};
    bool hasLayer = false;
    FramePacer pacer;
    double lastError = 0;
    uint64_t frames = 0;
    int32_t lastIndex = -1;
    struct {
        uint64_t frames = 0, clamped = 0, fallback = 0, layers = 0;
        int64_t lagSum = 0, lagMax = 0;
        double ageSum = 0, ageMax = 0, next = 0, predSum = 0, angSum = 0, angMax = 0;
    } stats;
    void report() {
        auto now = now_seconds();
        if (stats.next == 0)
            stats.next = now + 5;
        if (now < stats.next || !stats.frames)
            return;
        char text[384];
        snprintf(text, sizeof(text),
                 "Frame index stats: frames %llu, index lag avg %.2f max %lld, sample age avg %.1f ms max "
                 "%.1f ms, backward clamped %llu, no-recent fallback %llu, layers/frame %.2f, SteamVR "
                 "prediction avg %.1f ms, render-vs-newest angle avg %.2f max %.2f deg",
                 (unsigned long long)stats.frames, double(stats.lagSum) / stats.frames,
                 (long long)stats.lagMax, stats.ageSum * 1000 / stats.frames, stats.ageMax * 1000,
                 (unsigned long long)stats.clamped, (unsigned long long)stats.fallback,
                 double(stats.layers) / stats.frames, stats.predSum * 1000 / stats.frames,
                 stats.angSum / stats.frames, stats.angMax);
        log_message(text);
        auto keep = stats.next + 5;
        stats = {};
        stats.next = keep;
    }
    void erase(std::shared_ptr<Set> s) {
        if (deferred.valid)
            for (int i = 0; i < 3; i++)
                if (s->handles[i] && (deferred.packet.eye[0].handle == s->handles[i] ||
                                      deferred.packet.eye[1].handle == s->handles[i]))
                    dropDeferred();
        for (int i = 0; i < 3; i++) {
            auto h = s->handles[i];
            if (s->fds[i] >= 0)
                close(s->fds[i]);
            if (h) {
                vr::VRIPCResourceManager()->UnrefResource(h);
                sets.erase(h);
            }
            s->handles[i] = 0;
            s->fds[i] = -1;
        }
    }

  public:
    explicit DirectMode(State &s) : state(s) {}
    ~DirectMode() {
        {
            std::lock_guard l(mutex);
            dropDeferred();
        }
        sender.stop();
        std::lock_guard l(mutex);
        while (!sets.empty())
            erase(sets.begin()->second);
    }
    void CreateSwapTextureSet(uint32_t pid, const SwapTextureSetDesc_t *d, SwapTextureSet_t *out) override {
        std::lock_guard l(mutex);
        std::memset(out, 0, sizeof(*out));
        if (!d || d->nSampleCount > 1)
            return;
        if (!vr::VRIPCResourceManager()) {
            log_message("SteamVR IPC image interface is not ready");
            return;
        }
        auto set = std::make_shared<Set>();
        set->pid = pid;
        set->w = d->nWidth;
        set->h = d->nHeight;
        set->format = d->nFormat;
        try {
            for (int i = 0; i < 3; i++) {
                uint64_t h = 0;
                bool ok = vr::VRIPCResourceManager()->NewSharedVulkanImage(
                    d->nFormat, d->nWidth, d->nHeight, true, false, false, 1, 1,
                    VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                        VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT,
                    &h);
                if (!ok || !h)
                    throw std::runtime_error("SteamVR could not allocate shared Vulkan image");
                set->handles[i] = h;
                sets[h] = set;
                uint64_t ipc = 0;
                if (!vr::VRIPCResourceManager()->RefResource(h, &ipc))
                    throw std::runtime_error("SteamVR RefResource failed");
                if (!vr::VRIPCResourceManager()->ReceiveSharedFd(ipc, &set->fds[i])) {
                    vr::VRIPCResourceManager()->UnrefResource(h);
                    throw std::runtime_error("SteamVR shared-image FD unavailable");
                }
            }
            for (int i = 0; i < 3; i++)
                out->rSharedTextureHandles[i] = set->handles[i];
            log_message("Allocated eye swapchain " + std::to_string(d->nWidth) + "x" +
                        std::to_string(d->nHeight) + " format " + std::to_string(d->nFormat));
        } catch (const std::exception &e) {
            log_message(e.what());
            erase(set);
        }
    }
    void DestroySwapTextureSet(vr::SharedTextureHandle_t h) override {
        std::lock_guard l(mutex);
        auto it = sets.find(h);
        if (it != sets.end())
            erase(it->second);
    }
    void DestroyAllSwapTextureSets(uint32_t pid) override {
        std::lock_guard l(mutex);
        std::set<std::shared_ptr<Set>> found;
        for (auto &[h, s] : sets)
            if (s->pid == pid)
                found.insert(s);
        for (auto &s : found)
            erase(s);
    }
    void GetNextSwapTextureSetIndex(vr::SharedTextureHandle_t h[2], uint32_t (*indices)[2]) override {
        std::lock_guard l(mutex);
        for (int e = 0; e < 2; e++) {
            auto it = sets.find(h[e]);
            if (it != sets.end()) {
                auto s = it->second;
                s->index = sender.next(s->handles, (s->index + 1) % 3);
                if (indices)
                    (*indices)[e] = s->index;
            }
        }
    }
    void SubmitLayer(const SubmitLayerPerEye_t (&eyes)[2]) override {
        std::lock_guard l(mutex);
        stats.layers++;
        if (!hasLayer) {
            layer[0] = eyes[0];
            layer[1] = eyes[1];
            hasLayer = true;
        }
    }
    void Present(vr::SharedTextureHandle_t sync) override {
        {
            static bool logged = false;
            if (!logged) {
                logged = true;
                char t[96];
                snprintf(t, sizeof(t), "Present sync handle 0x%llx", (unsigned long long)sync);
                log_message(t);
            }
        }
        std::lock_guard l(mutex);
        if (!hasLayer)
            return;
        hasLayer = false;
        if (!state.fresh())
            return;
        try {
            auto t = state.get();
            auto q = matrix_quaternion(layer[0].mHmdPose);
            TrackingPacket best{};
            double score = 1e10, bestReceived = 0, now = now_seconds();
            int32_t latestIndex = -1;
            // Match only samples SteamVR could still be rendering from. A 4 s search
            // window let a still head pick arbitrary old (backwards) frame indices.
            {
                std::lock_guard sl(state.mutex);
                if (!state.history.empty())
                    latestIndex = state.history.back().t.frameIndex;
                for (auto &h : state.history) {
                    if (now - h.received > .1)
                        continue;
                    auto &p = h.t;
                    double dot = 0;
                    for (int i = 0; i < 4; i++)
                        dot += q[i] * p.head.q[i];
                    double s = 1 - std::abs(dot);
                    for (int i = 0; i < 3; i++)
                        s +=
                            std::pow(layer[0].mHmdPose.m[i][3] - (p.head.p[i] + (i == 1 ? p.floor : 0.f)), 2);
                    if (s <= score) {
                        score = s;
                        best = p;
                        bestReceived = h.received;
                    }
                }
                if (best.magic == 0 && !state.history.empty()) {
                    best = state.history.back().t;
                    bestReceived = state.history.back().received;
                    stats.fallback++;
                }
            }
            if (best.magic == 0 || best.frameIndex < 0)
                return;
            // The client compositor expects non-decreasing frame indices.
            int32_t bestOriginal = best.frameIndex;
            if (best.frameIndex < lastIndex &&
                lastIndex - best.frameIndex < 1000) // larger jump = client restarted its counter
            {
                best.frameIndex = lastIndex;
                stats.clamped++;
            }
            lastIndex = best.frameIndex;
            stats.frames++;
            int64_t lag = int64_t(latestIndex) - best.frameIndex;
            stats.lagSum += lag;
            stats.lagMax = std::max(stats.lagMax, lag);
            double age = now - bestReceived;
            stats.ageSum += age;
            stats.ageMax = std::max(stats.ageMax, age);
            static FILE *trace = [] {
                const char *on = getenv("VDSTREAMER_VR_TRACE");
                if (!on || std::string(on) != "1")
                    return (FILE *)nullptr;
                auto dir = bridge_directory();
                auto path = dir.substr(0, dir.rfind('/')) + "/logs/vr-driver-trace.csv";
                FILE *f = fopen(path.c_str(), "w");
                if (f)
                    fputs("t_us,chosen_index,latest_index,sample_age_ms,prediction_ms,render_vs_newest_deg,"
                          "head_speed_deg_s,clamped\n",
                          f);
                return f;
            }();
            static uint64_t traced = 0;
            if (trace && traced < 6000) {
                traced++;
                double speed =
                    std::sqrt(double(t.head.w[0]) * t.head.w[0] + double(t.head.w[1]) * t.head.w[1] +
                              double(t.head.w[2]) * t.head.w[2]) *
                    57.29577951308232;
                double dot = 0;
                for (int i = 0; i < 4; i++)
                    dot += q[i] * t.head.q[i];
                fprintf(trace, "%.0f,%d,%d,%.2f,%.2f,%.3f,%.1f,%d\n", now * 1e6, best.frameIndex, latestIndex,
                        (now - bestReceived) * 1000, layer[0].flHmdPosePredictionTimeInSecondsFromNow * 1000.,
                        2 * std::acos(std::min(1.0, std::abs(dot))) * 57.29577951308232, speed,
                        best.frameIndex != bestOriginal);
                if (traced % 120 == 0)
                    fflush(trace);
                if (traced == 6000) {
                    fclose(trace);
                    trace = nullptr;
                }
            }
            stats.predSum += layer[0].flHmdPosePredictionTimeInSecondsFromNow;
            {
                double dot = 0;
                for (int i = 0; i < 4; i++)
                    dot += q[i] * t.head.q[i];
                double ang = 2 * std::acos(std::min(1.0, std::abs(dot))) * 57.29577951308232;
                stats.angSum += ang;
                stats.angMax = std::max(stats.angMax, ang);
            }
            report();
            if (layer[0].hTexture != layer[1].hTexture && sets.count(layer[0].hTexture) &&
                sets.count(layer[1].hTexture) && sets.at(layer[0].hTexture) == sets.at(layer[1].hTexture))
                return;
            CapturePacket capture;
            int fds[2];
            uint64_t handles[2] = {layer[0].hTexture, layer[1].hTexture};
            for (int e = 0; e < 2; e++) {
                auto it = sets.find(handles[e]);
                if (it == sets.end())
                    return;
                auto s = it->second;
                int i = 0;
                while (i < 3 && s->handles[i] != handles[e])
                    i++;
                if (i == 3)
                    return;
                fds[e] = s->fds[i];
                auto &out = capture.eye[e];
                out.handle = handles[e];
                out.width = s->w;
                out.height = s->h;
                out.format = s->format;
                out.bounds[0] = layer[e].bounds.uMin;
                out.bounds[1] = layer[e].bounds.vMin;
                out.bounds[2] = layer[e].bounds.uMax;
                out.bounds[3] = layer[e].bounds.vMax;
            }
            auto &header = capture.frame;
            header.width = t.width * 3;
            header.height = t.height * 3 / 2;
            header.frameIndex = best.frameIndex;
            header.bytes = uint32_t(header.width) * header.height * 4;
            std::copy(q.begin(), q.end(), header.q);
            // Stage space: the VD client subtracts FloorHeight itself.
            for (int i = 0; i < 3; i++)
                header.p[i] = layer[0].mHmdPose.m[i][3];
            // These must describe the same eye projections that SteamVR rendered.
            // Never fall back to FramePacket's symmetric FOV / default IPD here.
            header.ipd = t.ipd;
            std::copy(t.fov, t.fov + 8, header.fov);
            if (frames == 0) {
                char geometry[384];
                snprintf(geometry, sizeof(geometry),
                         "Transmitted VR geometry: IPD %.5f, L FOV up %.4f down %.4f left %.4f right %.4f; R "
                         "FOV up %.4f down %.4f left %.4f right %.4f",
                         header.ipd, header.fov[0], header.fov[1], header.fov[2], header.fov[3],
                         header.fov[4], header.fov[5], header.fov[6], header.fov[7]);
                log_message(geometry);
            }
            {
                static double nextGeom = 0;
                if (now >= nextGeom) {
                    nextGeom = now + 5;
                    char g[512];
                    int n = 0;
                    for (int e = 0; e < 2; e++) {
                        auto &P = layer[e].mProjection.m;
                        auto &B = layer[e].bounds;
                        // From mProjection (OpenVR convention): tangents l,r,t,b of the frustum SteamVR
                        // rendered with.
                        double sx = P[0][0], ox = P[0][2], sy = P[1][1], oy = P[1][2];
                        double pl = sx ? (ox - 1) / sx : 0, pr = sx ? (ox + 1) / sx : 0,
                               pb = sy ? (oy - 1) / sy : 0, pt = sy ? (oy + 1) / sy : 0;
                        n += snprintf(g + n, sizeof(g) - n,
                                      "%s bounds u %.4f-%.4f v %.4f-%.4f proj tan l %.4f r %.4f t %.4f b "
                                      "%.4f | hmd fov l %.4f r %.4f u %.4f d %.4f; ",
                                      e ? "R" : "L", B.uMin, B.uMax, B.vMin, B.vMax, pl, pr, pt, pb,
                                      t.fov[e * 4 + 2], t.fov[e * 4 + 3], t.fov[e * 4], t.fov[e * 4 + 1]);
                    }
                    log_message(std::string("Layer geometry: ") + g);
                }
            }
            flushDeferred();
            deferred.packet = capture;
            deferred.fds[0] = fds[0];
            deferred.fds[1] = fds[1];
            sender.hold(capture.eye[0].handle, capture.eye[1].handle);
            deferred.valid = true;
            frames++;
            if (frames == 1)
                log_message("First real SteamVR stereo textures handed to host capture helper");
        } catch (const std::exception &e) {
            if (now_seconds() - lastError > 2) {
                log_message(std::string("VR frame capture: ") + e.what());
                lastError = now_seconds();
            }
        }
    }
    void PostPresent(const Throttling_t *throttle) override {
        auto t = state.get();
        auto now = now_seconds();
        auto deadline = pacer.next(now, std::max(30, t.fps), throttle ? throttle->nFramesToThrottle : 0);
        // Keep an absolute refresh phase. Restarting a full period at every Present
        // adds compositor rendering time to every frame and systematically undershoots Hz.
        auto delay = deadline - now_seconds();
        if (delay > 0 && delay < .25)
            std::this_thread::sleep_for(std::chrono::duration<double>(delay));
    }
    void GetFrameTiming(vr::DriverDirectMode_FrameTiming *f) override {
        if (f && f->m_nSize >= sizeof(*f)) {
            f->m_nNumFramePresents = 1;
            f->m_nNumMisPresented = 0;
            f->m_nNumDroppedFrames = 0;
            f->m_nReprojectionFlags = 0;
        }
    }
};

class Hmd : public vr::ITrackedDeviceServerDriver, public vr::IVRDisplayComponent {
  public:
    State &state;
    std::unique_ptr<DirectMode> direct;
    vr::TrackedDeviceIndex_t id = vr::k_unTrackedDeviceIndexInvalid;
    vr::VRInputComponentHandle_t proximity{};
    explicit Hmd(State &s) : state(s) {}
    vr::EVRInitError Activate(uint32_t objectId) override {
        id = objectId;
        auto t = state.get();
        auto p = vr::VRProperties();
        auto c = p->TrackedDeviceToPropertyContainer(id);
        p->SetStringProperty(c, vr::Prop_ModelNumber_String, "Virtual Desktop Linux Bridge");
        p->SetStringProperty(c, vr::Prop_ManufacturerName_String, "VD Linux interoperability");
        p->SetStringProperty(c, vr::Prop_TrackingSystemName_String, "vdlinux");
        p->SetStringProperty(c, vr::Prop_SerialNumber_String, "VD-LINUX-HMD");
        p->SetFloatProperty(c, vr::Prop_UserIpdMeters_Float, t.ipd);
        p->SetFloatProperty(c, vr::Prop_DisplayFrequency_Float, t.fps);
        p->SetFloatProperty(c, vr::Prop_SecondsFromVsyncToPhotons_Float, 1.f / t.fps);
        // Universe 2 has a calibrated identity standing pose in chaperone_info.vrchap.
        // Our former private universe had none: vrserver re-zeroed it every frame (C201).
        p->SetUint64Property(c, vr::Prop_CurrentUniverseId_Uint64, 2);
        p->SetBoolProperty(c, vr::Prop_DriverDirectModeSendsVsyncEvents_Bool, false);
        p->SetBoolProperty(c, vr::Prop_IsOnDesktop_Bool, false);
        p->SetBoolProperty(c, vr::Prop_Hmd_AllowsClientToControlTextureIndex, true);
        p->SetBoolProperty(c, vr::Prop_SupportsXrTextureSets_Bool, true);
        p->SetBoolProperty(c, vr::Prop_ContainsProximitySensor_Bool, true);
        vr::VRDriverInput()->CreateBooleanComponent(c, "/proximity", &proximity);
        direct = std::make_unique<DirectMode>(state);
        log_message("Real Quest tracking HMD activated");
        return vr::VRInitError_None;
    }
    void Deactivate() override {
        direct.reset();
        id = vr::k_unTrackedDeviceIndexInvalid;
    }
    void EnterStandby() override {}
    void *GetComponent(const char *name) override {
        if (!strcmp(name, vr::IVRDisplayComponent_Version))
            return static_cast<vr::IVRDisplayComponent *>(this);
        if (!strcmp(name, vr::IVRDriverDirectModeComponent_Version))
            return direct.get();
        return nullptr;
    }
    void DebugRequest(const char *, char *out, uint32_t size) override {
        if (size)
            out[0] = 0;
    }
    // The VD client already predicts the head pose ahead by its measured latency.
    // Zero HMD velocity so SteamVR does not extrapolate it a second time (ALVR's default too).
    vr::DriverPose_t GetPose() override {
        auto t = state.get();
        auto pose = driver_pose(t.head, state.fresh(), t.floor);
        for (int i = 0; i < 3; i++)
            pose.vecVelocity[i] = pose.vecAngularVelocity[i] = 0;
        return pose;
    }
    void GetWindowBounds(int32_t *x, int32_t *y, uint32_t *w, uint32_t *h) override {
        auto t = state.get();
        *x = *y = 0;
        *w = t.width * 2;
        *h = t.height;
    }
    bool IsDisplayOnDesktop() override { return false; }
    bool IsDisplayRealDisplay() override { return false; }
    void GetRecommendedRenderTargetSize(uint32_t *w, uint32_t *h) override {
        auto t = state.get();
        *w = t.width;
        *h = t.height;
    }
    void GetEyeOutputViewport(vr::EVREye eye, uint32_t *x, uint32_t *y, uint32_t *w, uint32_t *h) override {
        auto t = state.get();
        *x = eye * t.width;
        *y = 0;
        *w = t.width;
        *h = t.height;
    }
    // f = VD FovPort tangents {up,down,left,right}. OpenVR raw projection matches ALVR
    // (fov_to_tangents): top = tan(down angle) = -downTan, bottom = tan(up angle) = +upTan.
    void GetProjectionRaw(vr::EVREye eye, float *l, float *r, float *top, float *bottom) override {
        auto t = state.get();
        auto f = t.fov + eye * 4;
        *l = -f[2];
        *r = f[3];
        *top = -f[1];
        *bottom = f[0];
    }
    vr::DistortionCoordinates_t ComputeDistortion(vr::EVREye, float u, float v) override {
        vr::DistortionCoordinates_t d{};
        d.rfRed[0] = d.rfGreen[0] = d.rfBlue[0] = u;
        d.rfRed[1] = d.rfGreen[1] = d.rfBlue[1] = v;
        return d;
    }
    bool ComputeInverseDistortion(vr::HmdVector2_t *r, vr::EVREye, uint32_t, float u, float v) override {
        r->v[0] = u;
        r->v[1] = v;
        return true;
    }
    void update() {
        if (id != vr::k_unTrackedDeviceIndexInvalid) {
            auto pose = GetPose();
            vr::VRServerDriverHost()->TrackedDevicePoseUpdated(id, pose, sizeof(pose));
            vr::VRDriverInput()->UpdateBooleanComponent(proximity, state.fresh() && state.get().mounted, 0);
        }
    }
};
class Controller : public vr::ITrackedDeviceServerDriver {
    State &state;
    bool left;
    vr::TrackedDeviceIndex_t id = vr::k_unTrackedDeviceIndexInvalid;
    struct Input {
        vr::VRInputComponentHandle_t handle;
        const char *path;
        uint32_t mask;
        bool touch;
    };
    std::vector<Input> buttons;
    vr::VRInputComponentHandle_t trigger{}, grip{}, stickX{}, stickY{}, haptic{};
    uint32_t currentHeadset = 0;
    void refreshModel() {
        auto headset = state.headsetType.load();
        if (headset == currentHeadset)
            return;
        currentHeadset = headset;
        auto p = vr::VRProperties();
        auto c = p->TrackedDeviceToPropertyContainer(id);
        p->SetStringProperty(c, vr::Prop_ModelNumber_String, vdcontroller::model_name(headset, left));
        p->SetStringProperty(c, vr::Prop_RenderModelName_String, vdcontroller::render_model(headset, left));
        log_message(std::string(left ? "Left controller model: " : "Right controller model: ") +
                    vdcontroller::render_model(headset, left));
    }

  public:
    Controller(State &s, bool isLeft) : state(s), left(isLeft) {}
    vr::EVRInitError Activate(uint32_t objectId) override {
        id = objectId;
        auto p = vr::VRProperties();
        auto c = p->TrackedDeviceToPropertyContainer(id);
        p->SetStringProperty(c, vr::Prop_ManufacturerName_String, "Oculus");
        p->SetStringProperty(c, vr::Prop_TrackingSystemName_String, "vdlinux");
        p->SetStringProperty(c, vr::Prop_ControllerType_String, "oculus_touch");
        p->SetStringProperty(c, vr::Prop_SerialNumber_String, left ? "VD-LINUX-LEFT" : "VD-LINUX-RIGHT");
        p->SetStringProperty(c, vr::Prop_RegisteredDeviceType_String,
                             left ? "oculus/VD-LINUX-LEFT" : "oculus/VD-LINUX-RIGHT");
        p->SetStringProperty(c, vr::Prop_InputProfilePath_String, "{oculus}/input/touch_profile.json");
        p->SetInt32Property(c, vr::Prop_ControllerRoleHint_Int32,
                            left ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
        auto input = vr::VRDriverInput();
        auto boolean = [&](const char *path, uint32_t mask, bool touch = false) {
            Input b{};
            b.path = path;
            b.mask = mask;
            b.touch = touch;
            input->CreateBooleanComponent(c, path, &b.handle);
            buttons.push_back(b);
        };
        for (auto b : vdcontroller::boolean_inputs(left))
            boolean(b.path, b.mask, b.touch);
        refreshModel();
        input->CreateHapticComponent(c, "/output/haptic", &haptic);
        input->CreateScalarComponent(c, "/input/trigger/value", &trigger, vr::VRScalarType_Absolute,
                                     vr::VRScalarUnits_NormalizedOneSided);
        input->CreateScalarComponent(c, "/input/grip/value", &grip, vr::VRScalarType_Absolute,
                                     vr::VRScalarUnits_NormalizedOneSided);
        input->CreateScalarComponent(c, "/input/joystick/x", &stickX, vr::VRScalarType_Absolute,
                                     vr::VRScalarUnits_NormalizedTwoSided);
        input->CreateScalarComponent(c, "/input/joystick/y", &stickY, vr::VRScalarType_Absolute,
                                     vr::VRScalarUnits_NormalizedTwoSided);
        return vr::VRInitError_None;
    }
    bool hapticPacket(const vr::VREvent_t &event, HapticPacket &out) {
        if (id == vr::k_unTrackedDeviceIndexInvalid || !haptic ||
            event.eventType != vr::VREvent_Input_HapticVibration ||
            event.data.hapticVibration.componentHandle != haptic)
            return false;
        auto &value = event.data.hapticVibration;
        if (!std::isfinite(value.fAmplitude) || !std::isfinite(value.fDurationSeconds) ||
            !std::isfinite(value.fFrequency))
            return false;
        out.hand = left ? 0 : 1;
        out.amplitude = std::clamp(value.fAmplitude, 0.f, 1.f);
        out.duration = std::clamp(value.fDurationSeconds, 0.f, 5.f);
        out.frequency = std::max(0.f, value.fFrequency);
        return true;
    }
    void Deactivate() override {
        id = vr::k_unTrackedDeviceIndexInvalid;
        currentHeadset = 0;
        buttons.clear();
    }
    void EnterStandby() override {}
    void *GetComponent(const char *) override { return nullptr; }
    void DebugRequest(const char *, char *out, uint32_t size) override {
        if (size)
            out[0] = 0;
    }
    vr::DriverPose_t GetPose() override {
        auto t = state.get();
        auto body = controller_body_pose(left ? t.left : t.right, state.headsetType.load(), left);
        return driver_pose(body, state.fresh(), t.floor);
    }
    void update() {
        if (id == vr::k_unTrackedDeviceIndexInvalid)
            return;
        refreshModel();
        auto t = state.get();
        auto pose = GetPose();
        vr::VRServerDriverHost()->TrackedDevicePoseUpdated(id, pose, sizeof(pose));
        auto input = vr::VRDriverInput();
        for (auto b : buttons)
            input->UpdateBooleanComponent(b.handle, ((b.touch ? t.touches : t.buttons) & b.mask) != 0, 0);
        input->UpdateScalarComponent(trigger, t.axes[left ? 0 : 1], 0);
        input->UpdateScalarComponent(grip, t.axes[left ? 2 : 3], 0);
        input->UpdateScalarComponent(stickX, t.axes[left ? 4 : 6], 0);
        input->UpdateScalarComponent(stickY, t.axes[left ? 5 : 7], 0);
    }
};
class Provider : public vr::IServerTrackedDeviceProvider {
    State state;
    std::unique_ptr<Hmd> hmd;
    std::unique_ptr<Controller> left, right;
    int fd = -1;
    std::string path;
    bool registered = false;
    double heartbeat = 0;
    void readTracking() {
        TrackingPacket t;
        ssize_t n;
        while ((n = recv(fd, &t, sizeof(t), MSG_DONTWAIT | MSG_TRUNC)) > 0) {
            if (n == sizeof(CapabilitiesPacket)) {
                CapabilitiesPacket info{t.magic, t.version, uint32_t(t.frameIndex)};
                if (info.magic == 0x49444456 && info.version == 1 && info.headsetType <= 10000)
                    state.headsetType = info.headsetType;
            } else if (n == sizeof(t) && valid_tracking(t))
                state.set(t);
        }
    }
    void sendReady() {
        if (now_seconds() - heartbeat <= .25)
            return;
        uint32_t ready[3] = {0x54434456, 1, 1};
        sockaddr_un peer{};
        peer.sun_family = AF_UNIX;
        auto target = bridge_directory() + "/control.sock";
        if (target.size() < sizeof(peer.sun_path)) {
            std::strcpy(peer.sun_path, target.c_str());
            sendto(fd, ready, sizeof(ready), MSG_DONTWAIT | MSG_NOSIGNAL, (sockaddr *)&peer, sizeof(peer));
        }
        heartbeat = now_seconds();
    }
    void registerDevices() {
        if (registered || !state.fresh() || !state.get().head.tracked)
            return;
        registered = vr::VRServerDriverHost()->TrackedDeviceAdded("VD-LINUX-HMD", vr::TrackedDeviceClass_HMD,
                                                                  hmd.get());
        if (registered) {
            vr::VRServerDriverHost()->TrackedDeviceAdded("VD-LINUX-LEFT", vr::TrackedDeviceClass_Controller,
                                                         left.get());
            vr::VRServerDriverHost()->TrackedDeviceAdded("VD-LINUX-RIGHT", vr::TrackedDeviceClass_Controller,
                                                         right.get());
            log_message(
                "Registered Quest HMD and controllers from real tracking before driver Init returned");
        }
    }

  public:
    vr::EVRInitError Init(vr::IVRDriverContext *context) override {
        VR_INIT_SERVER_DRIVER_CONTEXT(context);
        state.reset();
        registered = false;
        heartbeat = 0;
        auto dir = bridge_directory();
        struct stat st{};
        if (lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid() ||
            (st.st_mode & 077) != 0) {
            log_message("Private VD bridge directory not ready: " + dir);
            return vr::VRInitError_Driver_Failed;
        }
        path = dir + "/tracking.sock";
        if (path.size() >= sizeof(sockaddr_un::sun_path))
            return vr::VRInitError_Driver_Failed;
        fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0)
            return vr::VRInitError_Driver_Failed;
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        std::strcpy(address.sun_path, path.c_str());
        unlink(path.c_str());
        if (bind(fd, (sockaddr *)&address, sizeof(address)) < 0) {
            close(fd);
            fd = -1;
            return vr::VRInitError_Driver_Failed;
        }
        chmod(path.c_str(), 0600);
        hmd = std::make_unique<Hmd>(state);
        left = std::make_unique<Controller>(state, true);
        right = std::make_unique<Controller>(state, false);
        // SteamVR queries HMD presence as soon as Init succeeds. Registering later
        // in RunFrame can trigger its wired-display Restart -> Shutdown sequence.
        // The ready heartbeat enables VD tracking; never fabricate a pose/device.
        double deadline = now_seconds() + 2;
        while (now_seconds() < deadline && !registered) {
            sendReady();
            readTracking();
            registerDevices();
            if (!registered)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (!registered) {
            log_message("No authenticated tracked headset during startup");
            Cleanup();
            return vr::VRInitError_Driver_WirelessHmdNotConnected;
        }
        return vr::VRInitError_None;
    }
    void Cleanup() override {
        registered = false;
        heartbeat = 0;
        right.reset();
        left.reset();
        hmd.reset();
        if (fd >= 0) {
            close(fd);
            fd = -1;
        }
        if (!path.empty())
            unlink(path.c_str());
        VR_CLEANUP_SERVER_DRIVER_CONTEXT();
    }
    const char *const *GetInterfaceVersions() override { return vr::k_InterfaceVersions; }
    void RunFrame() override {
        if (fd < 0)
            return;
        readTracking();
        sendReady();
        if (registered) {
            hmd->update();
            left->update();
            right->update();
        }
        vr::VREvent_t event{};
        while (vr::VRServerDriverHost()->PollNextEvent(&event, sizeof(event))) {
            HapticPacket packet;
            if (left->hapticPacket(event, packet) || right->hapticPacket(event, packet)) {
                sockaddr_un peer{};
                peer.sun_family = AF_UNIX;
                auto target = bridge_directory() + "/control.sock";
                if (target.size() < sizeof(peer.sun_path)) {
                    std::strcpy(peer.sun_path, target.c_str());
                    sendto(fd, &packet, sizeof(packet), MSG_DONTWAIT | MSG_NOSIGNAL, (sockaddr *)&peer,
                           sizeof(peer));
                }
            }
        }
    }
    bool ShouldBlockStandbyMode() override { return false; }
    void EnterStandby() override {}
    void LeaveStandby() override {}
};
static Provider provider;
extern "C" __attribute__((visibility("default"))) void *HmdDriverFactory(const char *name, int *error) {
    if (name && !strcmp(name, vr::IServerTrackedDeviceProvider_Version))
        return &provider;
    if (error)
        *error = vr::VRInitError_Init_InterfaceNotFound;
    return nullptr;
}
