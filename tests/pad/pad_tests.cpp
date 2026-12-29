#include "starlet/pad/pad.hpp"
#include "starlet/sdk/pad.h"

#include <cstdio>
#include <utility>
#include <vector>

using namespace starlet::sdk;

namespace {

using MotorCalls = std::vector<std::pair<unsigned, bool>>;

int failures = 0;
MotorCalls motor_calls;

void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
}

MotorCalls take_motor_calls() { return std::exchange(motor_calls, {}); }

void published_state() {
    PADInit();
    starlet::pad::publish(0, {.connected = true, .buttons = 0x100, .stick_x = -72, .trigger_right = 255});
    PADStatus status[PAD_CHANMAX];
    check(PADRead(status) == PAD_CHAN0_BIT, "only the connected controller has a motor");
    check(status[0].err == PAD_ERR_NONE && status[0].button == 0x100 && status[0].stickX == -72 &&
              status[0].triggerRight == 255,
          "PADRead returns the published state");
    check(status[1].err == PAD_ERR_NO_CONTROLLER, "the other channels are empty");
}

void motor() {
    PADControlMotor(0, PAD_MOTOR_RUMBLE);
    starlet::pad::set_motor_hook([](unsigned channel, bool on) { motor_calls.emplace_back(channel, on); });

    PADControlMotor(0, PAD_MOTOR_RUMBLE);
    PADControlMotor(0, PAD_MOTOR_STOP);
    PADControlMotor(3, PAD_MOTOR_STOP_HARD);
    check(take_motor_calls() == MotorCalls{{0, true}, {0, false}, {3, false}}, "both stop commands stop the motor");

    PADControlMotor(-1, PAD_MOTOR_RUMBLE);
    PADControlMotor(PAD_CHANMAX, PAD_MOTOR_RUMBLE);
    check(take_motor_calls().empty(), "a channel that does not exist is ignored");

    const u32 commands[PAD_CHANMAX] = {PAD_MOTOR_STOP, PAD_MOTOR_RUMBLE, PAD_MOTOR_STOP_HARD, PAD_MOTOR_RUMBLE};
    PADControlAllMotors(commands);
    check(take_motor_calls() == MotorCalls{{0, false}, {1, true}, {2, false}, {3, true}},
          "PADControlAllMotors sets every channel");
}

} // namespace

int main() {
    published_state();
    motor();
    return failures != 0;
}
