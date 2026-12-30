#include "driver.cpp"
#include <future>
#include <poll.h>
#include <iostream>
int main() {
    try {
        char pattern[] = "/tmp/vdvr-recovery-XXXXXX";
        auto dir = mkdtemp(pattern);
        if (!dir)
            throw std::runtime_error("test directory failed");
        setenv("VDSTREAMER_VR_IPC_DIR", dir, 1);
        std::string path = std::string(dir) + "/capture.sock";
        int server = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        std::strcpy(address.sun_path, path.c_str());
        if (bind(server, (sockaddr *)&address, sizeof(address)) || listen(server, 2))
            throw std::runtime_error("test server failed");
        std::atomic<int> done = 0;
        auto peer = std::async(std::launch::async, [&] {
            for (int phase = 0; phase < 2; phase++) {
                pollfd ready{server, POLLIN, 0};
                if (poll(&ready, 1, 5000) <= 0)
                    throw std::runtime_error("capture sender did not reconnect after drained ACK");
                int client = accept4(server, nullptr, nullptr, SOCK_CLOEXEC);
                CapturePacket packet{};
                char ancillary[CMSG_SPACE(sizeof(int) * 2)]{};
                iovec io{&packet, sizeof(packet)};
                msghdr msg{};
                msg.msg_iov = &io;
                msg.msg_iovlen = 1;
                msg.msg_control = ancillary;
                msg.msg_controllen = sizeof(ancillary);
                if (recvmsg(client, &msg, MSG_CMSG_CLOEXEC) != sizeof(packet))
                    throw std::runtime_error("capture test packet incomplete");
                for (auto c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c))
                    if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                        auto descriptors = (int *)CMSG_DATA(c);
                        size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                        for (size_t i = 0; i < count; i++)
                            close(descriptors[i]);
                    }
                char ack = phase == 0 ? 2 : 1;
                if (send(client, &ack, 1, MSG_NOSIGNAL) != 1)
                    throw std::runtime_error("capture ACK failed");
                close(client);
                done = phase + 1;
            }
        });
        int source = open("/dev/null", O_RDONLY | O_CLOEXEC);
        int descriptors[2] = {source, source};
        uint64_t slots[3] = {100, 101, 102};
        {
            CaptureSender sender;
            CapturePacket packet;
            packet.eye[0].handle = 100;
            packet.eye[1].handle = 200;
            for (int phase = 1; phase <= 2; phase++) {
                sender.submit(packet, descriptors);
                auto deadline = now_seconds() + 5;
                while (done < phase && now_seconds() < deadline)
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                if (done < phase)
                    throw std::runtime_error("missing capture peer");
                deadline = now_seconds() + 1;
                while (sender.next(slots, 0) != 0 && now_seconds() < deadline)
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                if (sender.next(slots, 0) != 0)
                    throw std::runtime_error("safe completed texture stayed quarantined");
            }
        }
        peer.get();
        close(source);
        close(server);
        unlink(path.c_str());
        rmdir(dir);
        std::cout << "{\"drained_gpu_ack_releases_lease\":true,\"sender_reconnects_to_new_helper\":true,"
                     "\"steamvr_started\":false}\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}
