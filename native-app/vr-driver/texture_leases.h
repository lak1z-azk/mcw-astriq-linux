#pragma once
#include <map>
#include <mutex>
#include <condition_variable>
#include <cstdint>
class TextureLeases {
    std::mutex mutex;
    std::condition_variable changed;
    std::map<uint64_t, unsigned> readers;

  public:
    void retain(uint64_t a, uint64_t b) {
        std::lock_guard lock(mutex);
        if (a)
            readers[a]++;
        if (b)
            readers[b]++;
    }
    void release(uint64_t a, uint64_t b) {
        {
            std::lock_guard lock(mutex);
            for (uint64_t h : {a, b}) {
                auto i = readers.find(h);
                if (i != readers.end() && --i->second == 0)
                    readers.erase(i);
            }
        }
        changed.notify_all();
    }
    uint32_t next(const uint64_t (&handles)[3], uint32_t preferred) {
        std::unique_lock lock(mutex);
        for (;;) {
            for (uint32_t step = 0; step < 3; step++) {
                uint32_t i = (preferred + step) % 3;
                if (!readers.count(handles[i]))
                    return i;
            }
            changed.wait(lock);
        }
    }
};
