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
    unsigned slots() const noexcept;

    // On the SDL event thread. Stops or starts a motor on the currently attached slot.
    // An absent or unsupported motor is a no-op; a new attachment starts stopped.
    void rumble(unsigned slot, bool enabled);
    // Shutdown only; may run on the quit watcher. No further rumble will start.
    void stop_rumble();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
