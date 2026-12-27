#pragma once
#include <cstdint>

namespace starlet::host::detail {

// SDL expiration is serviced by controller updates; renew while the guest requests rumble.
struct RumbleLease {
    bool active = false, unsupported = false;
    std::uint64_t next = 0;
    static constexpr std::uint32_t duration_ms = 250;
    static constexpr std::uint64_t refresh_ms = 100;

    template <class Emit> void command(bool on, std::uint64_t now, Emit emit) {
        if (!on) {
            stop(emit);
            return;
        }
        if (unsupported || active) return;
        active = emit(0xffff, 0xffff, duration_ms);
        unsupported = !active;
        next = now + refresh_ms;
    }
    template <class Emit> void tick(std::uint64_t now, Emit emit) {
        if (!active || now < next) return;
        if (!emit(0xffff, 0xffff, duration_ms)) {
            stop(emit);
            unsupported = true;
        } else next = now + refresh_ms;
    }
    template <class Emit> void stop(Emit emit) {
        if (active) emit(0, 0, 0);
        active = false;
        next = 0;
    }
    template <class Emit> void disconnect(Emit emit) {
        stop(emit);
        unsupported = false;
    }
};

} // namespace starlet::host::detail
