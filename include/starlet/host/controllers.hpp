#pragma once

#include "starlet/host/pad.hpp"

#include <functional>
#include <memory>

namespace starlet::host {

// In SDL's device order. A joystick without a mapping (SDL_GAMECONTROLLERCONFIG) is logged and left closed.
class Controllers {
public:
    using Log = std::function<void(const char* line)>;

    // slots: 1 to 4.
    explicit Controllers(unsigned slots = 1, Log log = nullptr);
    ~Controllers();
    Controllers(const Controllers&) = delete;
    Controllers& operator=(const Controllers&) = delete;

    // On the thread that pumps SDL's events.
    void update();
    // Any thread.
    Gamepad state(unsigned slot) const;
    // Any thread, for the next update(). Without a motor it does nothing.
    void motor(unsigned slot, bool on);
    unsigned slots() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
