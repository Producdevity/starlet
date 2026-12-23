#pragma once

#include "starlet/host/pad.hpp"

#include <functional>
#include <memory>

namespace starlet::host {

// SDL game controllers in SDL's device order. A joystick without a mapping (SDL_GAMECONTROLLERCONFIG)
// is logged and left closed.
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
    // Any thread. The sample from the last update; disconnected for an empty slot.
    Gamepad state(unsigned slot) const;
    unsigned slots() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
