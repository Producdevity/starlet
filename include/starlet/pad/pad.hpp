#pragma once

#include <cstdint>

namespace starlet::pad {

// Sticks within a real controller's clamped range: about +-72, +-59 for the C stick.
struct PadState {
    bool connected = false;
    std::uint16_t buttons = 0;
    std::int8_t stick_x = 0, stick_y = 0, substick_x = 0, substick_y = 0;
    std::uint8_t trigger_left = 0, trigger_right = 0;
};

// Any thread.
void publish(unsigned channel, const PadState&);

// Called by every PADRead first.
void set_read_hook(void (*hook)());

// Called by PADControlMotor and PADControlAllMotors on the game's thread, also when the motor is already in that state.
void set_motor_hook(void (*hook)(unsigned channel, bool on));

}
