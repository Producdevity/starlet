#include "starlet/host/controllers.hpp"
#include "rumble_lease.hpp"

#include <SDL.h>
#include <dlfcn.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <tuple>
#include <vector>

using namespace starlet::host;

namespace {

void require(bool ok, const char* why) {
    if (!ok) {
        std::fprintf(stderr, "rumble: %s\n", why);
        std::exit(1);
    }
}

void lease() {
    detail::RumbleLease motor;
    using Request = std::tuple<unsigned, unsigned, unsigned>;
    constexpr Request on{65535, 65535, 250}, off{0, 0, 0};
    std::vector<Request> calls;
    bool supported = true;
    auto emit = [&](unsigned lo, unsigned hi, unsigned ms) { calls.emplace_back(lo, hi, ms); return supported; };
    motor.command(false, 0, emit);
    motor.tick(1000, emit);
    require(calls.empty(), "idle emits no requests");
    motor.command(true, 10, emit);
    motor.command(true, 11, emit);
    motor.tick(109, emit);
    require(calls == std::vector<Request>{on}, "start, duplicate suppression and refresh interval");
    motor.tick(110, emit);
    require(calls == std::vector<Request>{on, on}, "renew finite duration");
    motor.command(false, 111, emit);
    motor.tick(999, emit);
    require(calls == std::vector<Request>{on, on, off}, "explicit stop cancels renewal");
    supported = false;
    motor.command(true, 1000, emit);
    auto count = calls.size();
    motor.command(true, 1100, emit);
    motor.tick(1200, emit);
    require(calls.size() == count && motor.unsupported && !motor.active, "unsupported not retried");
    motor.disconnect(emit);
    supported = true;
    motor.command(true, 1300, emit);
    require(motor.active && calls.back() == on, "new attachment accepts command");
    supported = false;
    motor.tick(1400, emit);
    require(!motor.active && motor.unsupported && calls.back() == off, "failed refresh attempts explicit stop");
    std::puts("rumble lease: start, stop, renewal, unsupported, reconnect, refresh failure");
}

#if SDL_VERSION_ATLEAST(2, 24, 0)
struct Motor {
    bool supported = true;
    std::atomic<bool> hold{false}, entered{false}, released{false}, timeout{false};
    using Request = std::pair<unsigned, unsigned>;
    std::vector<Request> calls;
};
void SDLCALL virtual_update(void* userdata) {
    auto& motor = *static_cast<Motor*>(userdata);
    if (!motor.hold.exchange(false)) return;
    motor.entered = true;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!motor.released.load()) {
        if (std::chrono::steady_clock::now() >= deadline) { motor.timeout = true; return; }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
int SDLCALL virtual_rumble(void* userdata, Uint16 low, Uint16 high) {
    auto& motor = *static_cast<Motor*>(userdata);
    motor.calls.emplace_back(low, high);
    return motor.supported ? 0 : -1;
}

int virtual_controllers() {
    using Attach = int(SDLCALL*)(const SDL_VirtualJoystickDesc*);
    using Detach = int(SDLCALL*)(int);
    auto attach = reinterpret_cast<Attach>(dlsym(RTLD_DEFAULT, "SDL_JoystickAttachVirtualEx"));
    auto detach = reinterpret_cast<Detach>(dlsym(RTLD_DEFAULT, "SDL_JoystickDetachVirtual"));
    if (!attach || !detach) return 77;
    require(SDL_Init(SDL_INIT_GAMECONTROLLER) == 0, "SDL init");
    // Do not operate real controllers while testing.
    if (SDL_NumJoysticks() != 0) { SDL_Quit(); return 77; }
    auto create = [&](Motor& motor) {
        SDL_VirtualJoystickDesc desc{};
        desc.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
        desc.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
        desc.naxes = SDL_CONTROLLER_AXIS_MAX;
        desc.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
        desc.name = "Starlet virtual rumble controller";
        desc.userdata = &motor;
        desc.Rumble = virtual_rumble;
        desc.Update = virtual_update;
        auto index = attach(&desc);
        require(index >= 0, "attach virtual controller");
        return SDL_JoystickGetDeviceInstanceID(index);
    };
    auto remove = [&](SDL_JoystickID id) {
        for (int i = 0; i < SDL_NumJoysticks(); ++i) {
            if (SDL_JoystickGetDeviceInstanceID(i) == id) { require(detach(i) == 0, "detach virtual controller"); return; }
        }
        require(false, "virtual controller missing");
    };
    constexpr Motor::Request on{65535, 65535}, off{0, 0};
    Motor first, second, replacement;
    second.supported = false;
    auto a = create(first), b = create(second);
    {
        Controllers pads(2);
        pads.update();
        require(pads.state(0).connected && pads.state(1).connected, "two controllers assigned");
        pads.rumble(3, true);
        require(first.calls.empty() && second.calls.empty(), "invalid slot ignored");
        pads.rumble(0, true);
        require(first.calls == std::vector<Motor::Request>{on} && second.calls.empty(), "motor routed to slot 0");
        pads.rumble(0, false);
        require(first.calls.back() == off, "stop routed to slot 0");
        pads.rumble(1, true);
        auto count = second.calls.size();
        require(count == 1, "unsupported motor attempted once");
        pads.rumble(1, true);
        pads.update();
        require(second.calls.size() == count, "unsupported motor not retried");
        pads.rumble(0, true);
        SDL_Delay(300);
        SDL_GameControllerUpdate();
        require(first.calls.back() == off, "SDL-serviced expiration");
        pads.update();
        require(first.calls.back() == on, "active lease renews after serviced expiration");
        remove(a);
        pads.update();
        require(!pads.state(0).connected && pads.state(1).connected, "slot survives detach");
        pads.rumble(0, true);
        a = create(replacement);
        pads.update();
        require(pads.state(0).connected && replacement.calls.empty(), "replacement starts stopped");
        pads.rumble(0, true);
        require(replacement.calls == std::vector<Motor::Request>{on}, "replacement receives new guest command");
        std::thread shutdown([&]{ pads.stop_rumble(); });
        shutdown.join();
        require(replacement.calls.back() == off, "quit watcher explicit stop");
        count = replacement.calls.size();
        pads.rumble(0, true);
        pads.update();
        require(replacement.calls.size() == count, "shutdown prevents further starts");
    }
    remove(a);
    remove(b);
    Motor stalled;
    a = create(stalled);
    {
        Controllers pads(1);
        pads.update();
        pads.rumble(0, true);
        require(stalled.calls.back() == on, "motor active before blocked update");
        stalled.hold = true;
        std::thread watchdog([&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!stalled.entered.load() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (stalled.entered.load()) pads.stop_rumble();
            stalled.released = true;
        });
        pads.update();
        watchdog.join();
        require(stalled.entered.load() && !stalled.timeout.load(), "quit watcher does not block on SDL update");
        require(stalled.calls.back() == off, "update completes pending shutdown stop");
    }
    remove(a);
    SDL_Quit();
    std::puts("rumble virtual controllers: per-slot routing, stop, SDL expiration, unsupported, hotplug, shutdown, blocked update");
    return 0;
}
#else
int virtual_controllers() { return 77; }
#endif

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && !std::strcmp(argv[1], "virtual")) return virtual_controllers();
    lease();
}
