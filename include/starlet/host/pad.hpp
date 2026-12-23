#pragma once

#include <cstdint>

namespace starlet::host {

// In the order of SDL_GameControllerButton, then the triggers. Face buttons are named by place.
enum class Input : std::uint8_t {
    south,  // SDL A
    east,   // SDL B
    west,   // SDL X
    north,  // SDL Y
    back,
    guide,
    start,
    left_stick,
    right_stick,
    left_shoulder,
    right_shoulder,
    dpad_up,
    dpad_down,
    dpad_left,
    dpad_right,
    left_trigger,
    right_trigger,
};
constexpr std::uint32_t bit(Input input) { return 1u << unsigned(input); }

struct Gamepad {
    bool connected = false;
    std::uint32_t buttons = 0;  // bit(Input), south to dpad_right
    // -32768..32767, positive right and down.
    std::int16_t left_x = 0, left_y = 0, right_x = 0, right_y = 0;
    std::int16_t left_trigger = 0, right_trigger = 0;  // 0..32767
    // The mapping binds both axes. A bound stick may still be absent: muOS binds all four axes on
    // every handheld.
    bool left_stick_bound = false, right_stick_bound = false;
};
// A trigger counts above trigger_threshold.
bool pressed(const Gamepad& pad, Input input, std::int16_t trigger_threshold);

struct StickResponse {
    enum class Shape : std::uint8_t {
        radial,  // the dead zone and scaling apply to the stick's length
        axial,   // they apply to each axis alone
        // A GameCube controller's gate, then the console's octagonal clamp. Uses only range and the gate_
        // fields; the result is whole console units divided by range.
        gamecube,
    };
    Shape shape = Shape::radial;
    int dead_zone = 0;     // raw deflection at or below this reads 0
    bool rescale = false;  // values start at 0 at the dead zone's edge instead of jumping to it
    float full = 32767;    // raw deflection that reads as 1
    bool circle = false;   // limit the length to 1
    int range = 0;         // the console's value for a deflection of 1
    int gate_radius = 0;     // the controller's raw value at full deflection
    int gate_dead_zone = 15; // raw value each axis loses
    int gate_corner = 0;     // the console's value on each axis at a full diagonal
};
// Each within -1..1; up is positive, unlike SDL's.
struct Stick {
    float x = 0, y = 0;
};
Stick read_stick(std::int16_t x, std::int16_t y, const StickResponse& response);
// Rounds half away from zero.
std::int8_t stick_value(float value, int range);

// The PAD_BUTTON_* bits.
namespace pad_button {
constexpr std::uint16_t left = 0x0001, right = 0x0002, down = 0x0004, up = 0x0008, z = 0x0010, r = 0x0020, l = 0x0040,
                        a = 0x0100, b = 0x0200, x = 0x0400, y = 0x0800, start = 0x1000;
}

// As PADRead reports it.
struct GameCubePad {
    bool connected = false;
    std::uint16_t buttons = 0;
    std::int8_t stick_x = 0, stick_y = 0, substick_x = 0, substick_y = 0;
    std::uint8_t trigger_left = 0, trigger_right = 0;
};

// Each button holds the bit(Input) of every control that presses it.
struct GameCubeMapping {
    std::uint32_t a = 0, b = 0, x = 0, y = 0, z = 0, l = 0, r = 0, start = 0;
    std::uint32_t up = 0, down = 0, left = 0, right = 0;
    std::int16_t trigger_threshold = 16000;
    // from_axis: the trigger's axis. full_when_pressed: 255 while the digital L or R is pressed.
    struct Analog {
        bool from_axis = false;
        bool full_when_pressed = true;
    };
    Analog trigger_left, trigger_right;
    StickResponse main_stick, c_stick;
};
GameCubePad to_gamecube(const Gamepad& pad, const GameCubeMapping& mapping);

}
