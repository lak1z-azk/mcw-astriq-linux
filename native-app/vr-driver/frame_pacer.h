#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
// Absolute monotonic refresh clock; no accumulated render-time drift or catch-up burst.
class FramePacer {
    double deadline = 0, period = 0;

  public:
    double next(double now, int fps, uint32_t throttle = 0) {
        double step = 1.0 / std::clamp(fps, 30, 144);
        if (deadline == 0 || std::abs(step - period) > 1e-9) {
            period = step;
            deadline = now + step;
        } else {
            deadline += step;
            if (deadline <= now + 1e-9)
                deadline += std::max(1.0, std::floor((now - deadline) / step + 1e-7) + 1) * step;
        }
        deadline += std::min(throttle, 5u) * step;
        return deadline;
    }
};
