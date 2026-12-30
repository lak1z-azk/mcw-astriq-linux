#pragma once
#include "bridge_protocol.h"
#include <array>
#include <algorithm>
struct TipTransform {
    float x, y, z, pitch;
};
inline TipTransform model_tip(uint32_t headset, bool left) {
    if (headset == 259u && left == true)
        return {0.00629f, -0.02522f, 0.03469f, -39.4f};
    if (headset == 259u && left == false)
        return {-0.00629f, -0.02522f, 0.03469f, -39.4f};
    if (headset == 320u && left == true)
        return {0.016694f, -0.02522f, 0.024687f, -37.4f};
    if (headset == 320u && left == false)
        return {-0.016694f, -0.02522f, 0.024687f, -37.4f};
    if (headset == 400u && left == true)
        return {0.016694f, -0.02522f, 0.024687f, -37.4f};
    if (headset == 400u && left == false)
        return {-0.016694f, -0.02522f, 0.024687f, -37.4f};
    if (headset == 1000u && left == true)
        return {0.016694f, -0.02522f, 0.024687f, -37.4f};
    if (headset == 1000u && left == false)
        return {-0.016694f, -0.02522f, 0.024687f, -37.4f};
    if (headset == 1001u && left == true)
        return {0.016694f, -0.02522f, 0.024687f, -37.4f};
    if (headset == 1001u && left == false)
        return {-0.016694f, -0.02522f, 0.024687f, -37.4f};
    return model_tip(320, left);
}
inline std::array<float, 3> rotate_vector(const float q[4], const std::array<float, 3> &v) {
    std::array<float, 3> t{2 * (q[1] * v[2] - q[2] * v[1]), 2 * (q[2] * v[0] - q[0] * v[2]),
                           2 * (q[0] * v[1] - q[1] * v[0])};
    return {v[0] + q[3] * t[0] + q[1] * t[2] - q[2] * t[1], v[1] + q[3] * t[1] + q[2] * t[0] - q[0] * t[2],
            v[2] + q[3] * t[2] + q[0] * t[1] - q[1] * t[0]};
}
inline PosePacket controller_body_pose(const PosePacket &raw, uint32_t headset, bool left) {
    PosePacket out = raw;
    auto tip = model_tip(headset, left);
    float half = -tip.pitch * 3.14159265358979323846f / 360.f;
    float adjustment[4] = {std::sin(half), 0, 0, std::cos(half)};
    auto origin = rotate_vector(adjustment, {-tip.x, -tip.y, -tip.z});
    // The stock Quest client's Session adds +55mm Z to the OpenXR aim pose.
    // Undo that translation, then undo the installed model's tip transform.
    origin[2] -= .055f;
    auto offset = rotate_vector(raw.q, origin);
    for (int i = 0; i < 3; i++)
        out.p[i] += offset[i];
    out.v[0] += raw.w[1] * offset[2] - raw.w[2] * offset[1];
    out.v[1] += raw.w[2] * offset[0] - raw.w[0] * offset[2];
    out.v[2] += raw.w[0] * offset[1] - raw.w[1] * offset[0];
    out.q[0] = raw.q[3] * adjustment[0] + raw.q[0] * adjustment[3];
    out.q[1] = raw.q[1] * adjustment[3] + raw.q[2] * adjustment[0];
    out.q[2] = raw.q[2] * adjustment[3] - raw.q[1] * adjustment[0];
    out.q[3] = raw.q[3] * adjustment[3] - raw.q[0] * adjustment[0];
    return out;
}
inline float stage_height(float localY, float floor) { return localY + floor; }
