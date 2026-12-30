#include "driver.cpp"
#include <iostream>
#include <stdexcept>
#include <limits>
static void check(bool value, const char *text) {
    if (!value)
        throw std::runtime_error(text);
}
int main() {
    try {
        PosePacket head{};
        head.q[3] = 1;
        head.tracked = 1;
        auto seated = driver_pose(head, true, 1.25f);
        head.p[1] = 1.25f;
        auto standing = driver_pose(head, true, 0);
        double seatedY = seated.vecPosition[1] + seated.vecWorldFromDriverTranslation[1],
               standingY = standing.vecPosition[1] + standing.vecWorldFromDriverTranslation[1];
        check(std::abs(seatedY - standingY) < 1e-6 && std::abs(seatedY - 1.25) < 1e-6,
              "actual driver did not apply floor origin");
        check(std::abs(stage_height(0, 1.25f) - 1.25f) < 1e-6, "seated local origin remained at floor");
        check(std::abs(stage_height(1.25f, 0) - 1.25f) < 1e-6, "stage tracking got an extra height");
        int cases = 0;
        for (uint32_t hmd : {259u, 320u, 400u, 1000u, 1001u})
            for (bool left : {true, false})
                for (int sample = 0; sample < 24; sample++) {
                    PosePacket raw{};
                    float angle = sample * .13f;
                    raw.q[0] = std::sin(angle) * .3f;
                    raw.q[1] = std::sin(angle) * .4f;
                    raw.q[2] = std::sin(angle) * .8660254f;
                    raw.q[3] = std::cos(angle);
                    float norm = 0;
                    for (float q : raw.q)
                        norm += q * q;
                    for (float &q : raw.q)
                        q /= std::sqrt(norm);
                    raw.p[0] = .2f;
                    raw.p[1] = -.1f;
                    raw.p[2] = -.4f;
                    auto body = controller_body_pose(raw, hmd, left);
                    auto tip = model_tip(hmd, left);
                    auto offset = rotate_vector(body.q, {tip.x, tip.y, tip.z});
                    auto stock = rotate_vector(raw.q, {0, 0, .055f});
                    for (int i = 0; i < 3; i++)
                        check(std::abs(body.p[i] + offset[i] + stock[i] - raw.p[i]) < 2e-6,
                              "model tip did not reconstruct original VD aim pose");
                    float half = tip.pitch * 3.14159265358979323846f / 360.f, s = std::sin(half),
                          c = std::cos(half);
                    float reconstructed[4] = {body.q[3] * s + body.q[0] * c, body.q[1] * c + body.q[2] * s,
                                              body.q[2] * c - body.q[1] * s, body.q[3] * c - body.q[0] * s};
                    for (int i = 0; i < 4; i++)
                        check(std::abs(reconstructed[i] - raw.q[i]) < 2e-6,
                              "aim/model orientation roundtrip failed");
                    cases++;
                }
        std::cout << "{\"floor_uses_client_height\":true,\"seated_and_stage_height_agree\":true,\"client_"
                     "render_pose_floor_roundtrip\":true,\"aim_model_pose_roundtrips\":"
                  << cases
                  << ",\"arbitrary_calibration_angles_used\":false,\"physical_headset_used\":false}\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}
