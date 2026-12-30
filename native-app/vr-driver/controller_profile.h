#pragma once
#include <cstdint>
#include <vector>
namespace vdcontroller {
struct BooleanInput {
    const char *path;
    uint32_t mask;
    bool touch = false;
};
inline const char *render_model(uint32_t headset, bool left) {
    switch (headset) {
    case 259:
        return left ? "oculus_quest_controller_left" : "oculus_quest_controller_right";
    case 400:
        return left ? "oculus_quest_pro_controller_left" : "oculus_quest_pro_controller_right";
    case 1000:
    case 1001:
        return left ? "oculus_quest_plus_controller_left" : "oculus_quest_plus_controller_right";
    default:
        return left ? "oculus_quest2_controller_left" : "oculus_quest2_controller_right";
    }
}
inline const char *model_name(uint32_t headset, bool left) {
    switch (headset) {
    case 259:
        return left ? "Oculus Quest Left Controller" : "Oculus Quest Right Controller";
    case 400:
        return left ? "Meta Quest Pro Left Controller" : "Meta Quest Pro Right Controller";
    case 1000:
    case 1001:
        return left ? "Meta Quest Touch Plus Left Controller" : "Meta Quest Touch Plus Right Controller";
    default:
        return left ? "Oculus Quest 2 Left Controller" : "Oculus Quest 2 Right Controller";
    }
}
// Values independently verified against the active vendor ControllerButtonFlags
// and ControllerTouchFlags enums, whose trigger/grip and thumb-rest bits overlap.
inline std::vector<BooleanInput> boolean_inputs(bool left) {
    return {{left ? "/input/x/click" : "/input/a/click", left ? 4u : 1u},
            {left ? "/input/y/click" : "/input/b/click", left ? 8u : 2u},
            {left ? "/input/x/touch" : "/input/a/touch", left ? 4u : 1u, true},
            {left ? "/input/y/touch" : "/input/b/touch", left ? 8u : 2u, true},
            {"/input/joystick/click", left ? 128u : 16u},
            {"/input/joystick/touch", left ? 128u : 16u, true},
            {"/input/trigger/touch", left ? 256u : 32u, true},
            {"/input/trigger/click", left ? 256u : 32u},
            {"/input/grip/click", left ? 512u : 64u},
            {"/input/thumbrest/touch", left ? 512u : 64u, true},
            {"/input/system/click", left ? 1024u : 2048u}};
}
} // namespace vdcontroller
