#pragma once
#include "bridge_protocol.h"
#include <sys/socket.h>
#include <sys/un.h>
#include <array>
#include <vector>
#include <cstring>
class GpuTransport {
    int fd = -1;
    bool transfer(void *bytes, size_t size, bool writing) {
        auto p = static_cast<uint8_t *>(bytes);
        while (size) {
            ssize_t n = writing ? send(fd, p, size, MSG_NOSIGNAL) : recv(fd, p, size, 0);
            if (n <= 0)
                return false;
            p += n;
            size -= n;
        }
        return true;
    }
    void connectBackend() {
        if (fd >= 0)
            return;
        fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0)
            throw std::runtime_error("GPU encoded socket failed");
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        auto path = getenv("VDSTREAMER_VR_FRAME_SOCKET") ? std::string(getenv("VDSTREAMER_VR_FRAME_SOCKET"))
                                                         : bridge_directory() + "/frames.sock";
        if (path.size() >= sizeof(address.sun_path))
            throw std::runtime_error("GPU encoded socket path too long");
        std::strcpy(address.sun_path, path.c_str());
        timeval timeout{5, 0};
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        if (connect(fd, (sockaddr *)&address, sizeof(address)))
            throw std::runtime_error("GPU encoded backend unavailable");
        ucred peer{};
        socklen_t length = sizeof(peer);
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) || peer.uid != getuid())
            throw std::runtime_error("GPU encoded peer is not the same user");
    }
    // ACK word: low 16 bits = negotiated fps (0 = stop), bit 16 = client asked for a keyframe.
    uint32_t reply() {
        uint32_t data[2]{};
        if (!transfer(data, sizeof(data), false) || data[0] != 0x4b434156)
            throw std::runtime_error("GPU encoding acknowledgement lost");
        keyframeRequested = (data[1] & 0x10000u) != 0;
        uint32_t rate = data[1] & 0xffffu;
        if ((data[1] & ~0x1ffffu) || (rate != 0 && (rate < 30 || rate > 144)))
            throw std::runtime_error("Invalid negotiated GPU frame rate");
        return rate;
    }

  public:
    bool keyframeRequested = false;
    ~GpuTransport() {
        if (fd >= 0)
            close(fd);
    }
    uint32_t prepare(FramePacket frame) {
        connectBackend();
        frame.magic = 0x57465656;
        if (!transfer(&frame, sizeof(frame), true))
            throw std::runtime_error("GPU warmup request failed");
        return reply();
    }
    uint32_t sendPair(FramePacket frame, std::array<std::vector<uint8_t>, 2> &pair) {
        frame.magic = 0x45465656;
        uint32_t sizes[2] = {uint32_t(pair[0].size()), uint32_t(pair[1].size())};
        if (!sizes[0] || !sizes[1] || sizes[0] > 8 * 1024 * 1024 || sizes[1] > 8 * 1024 * 1024)
            throw std::runtime_error("Invalid GPU stereo output size");
        if (!transfer(&frame, sizeof(frame), true) || !transfer(sizes, sizeof(sizes), true) ||
            !transfer(pair[0].data(), sizes[0], true) || !transfer(pair[1].data(), sizes[1], true))
            throw std::runtime_error("GPU encoded pair write failed");
        return reply();
    }
};
