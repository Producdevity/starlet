#include "starlet/host/controllers.hpp"

#include <SDL.h>

#include "rumble_lease.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(__ELF__)
// From sbc-port-overlay; null unless the port links it.
extern "C" uint32_t spo_face_button(uint32_t) __attribute__((weak));
#endif

namespace starlet::host {
namespace {

unsigned face_mapped(unsigned button) {
#if defined(__ELF__)
    if (spo_face_button) return unsigned(spo_face_button(button));
#endif
    return button;
}

constexpr unsigned max_slots = 4;

bool bound(SDL_GameController* controller, SDL_GameControllerAxis axis) {
    return SDL_GameControllerGetBindForAxis(controller, axis).bindType != SDL_CONTROLLER_BINDTYPE_NONE;
}

Gamepad sample(SDL_GameController* controller) {
    Gamepad pad;
    pad.connected = true;
    for (unsigned i = 0; i <= unsigned(Input::dpad_right); ++i)
        if (SDL_GameControllerGetButton(controller, SDL_GameControllerButton(face_mapped(i)))) pad.buttons |= bit(Input(i));
    pad.left_x = SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_LEFTX);
    pad.left_y = SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_LEFTY);
    pad.right_x = SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_RIGHTX);
    pad.right_y = SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_RIGHTY);
    pad.left_trigger = SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
    pad.right_trigger = SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
    // SDL can remap an open controller.
    pad.left_stick_bound = bound(controller, SDL_CONTROLLER_AXIS_LEFTX) && bound(controller, SDL_CONTROLLER_AXIS_LEFTY);
    pad.right_stick_bound = bound(controller, SDL_CONTROLLER_AXIS_RIGHTX) && bound(controller, SDL_CONTROLLER_AXIS_RIGHTY);
    return pad;
}

}

struct Controllers::Impl {
    unsigned slots = 1;
    Log log;
    std::array<SDL_GameController*, max_slots> open{};
    mutable std::mutex mutex;
    std::array<Gamepad, max_slots> latest{};
    std::mutex motor_mutex;
    std::array<detail::RumbleLease, max_slots> motors{};
    std::atomic<bool> stopping{false};
    int reported_unmapped = -1;

    static std::uint64_t now_ms() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    auto emit(unsigned slot) {
        return [this, slot](std::uint16_t low, std::uint16_t high, std::uint32_t ms) {
            return open[slot] && SDL_GameControllerRumble(open[slot], low, high, ms) == 0;
        };
    }

    void say(const std::string& line) const {
        if (log) log(line.c_str());
    }

    bool is_open(SDL_JoystickID id) const {
        for (unsigned slot = 0; slot < slots; ++slot)
            if (open[slot] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(open[slot])) == id) return true;
        return false;
    }

    // Newer SDL keeps a CRC in GUID bytes 2 and 3, which mappings do not have.
    void report_unmapped(std::vector<std::string>& messages) {
        const int count = SDL_NumJoysticks();
        if (count == reported_unmapped) return;
        reported_unmapped = count;
        std::string joysticks;
        for (int i = 0; i < count; ++i) {
            SDL_JoystickGUID id = SDL_JoystickGetDeviceGUID(i);
            id.data[2] = id.data[3] = 0;
            char guid[33];
            SDL_JoystickGetGUIDString(id, guid, sizeof guid);
            const char* name = SDL_JoystickNameForIndex(i);
            joysticks += std::string(i ? ", " : ": ") + guid + " " + (name ? name : "unnamed");
        }
        messages.push_back("Controller: none of " + std::to_string(count) + " joysticks has an SDL mapping" + joysticks);
    }

    void attach(std::vector<std::string>& messages) {
        const int count = SDL_NumJoysticks();
        for (int index = 0; index < count; ++index) {
            unsigned slot = 0;
            while (slot < slots && open[slot]) ++slot;
            if (slot == slots) return;
            if (!SDL_IsGameController(index) || is_open(SDL_JoystickGetDeviceInstanceID(index))) continue;
            SDL_GameController* controller = SDL_GameControllerOpen(index);
            if (!controller) {
                const char* name = SDL_JoystickNameForIndex(index);
                messages.push_back(std::string("Controller: cannot open ") + (name ? name : "unnamed") + ": " + SDL_GetError());
                continue;
            }
            open[slot] = controller;
            char* mapping = SDL_GameControllerMapping(controller);
            const char* name = SDL_GameControllerName(controller);
            messages.push_back("Controller " + std::to_string(slot + 1) + ": " + (mapping ? mapping : name ? name : "unnamed"));
            SDL_free(mapping);
        }
    }

    void update() {
        std::array<Gamepad, max_slots> sampled{};
        std::vector<std::string> messages;
        {
            std::lock_guard<std::mutex> lock(motor_mutex);
            SDL_GameControllerUpdate();
            for (unsigned slot = 0; slot < slots; ++slot)
                if (open[slot] && !SDL_GameControllerGetAttached(open[slot])) {
                    motors[slot].disconnect(emit(slot));
                    SDL_GameControllerClose(open[slot]);
                    open[slot] = nullptr;
                    messages.push_back("Controller " + std::to_string(slot + 1) + ": removed");
                }
            attach(messages);
            bool any = false;
            for (unsigned slot = 0; slot < slots; ++slot)
                if (open[slot]) {
                    sampled[slot] = sample(open[slot]);
                    any = true;
                    if (stopping.load(std::memory_order_relaxed)) motors[slot].stop(emit(slot));
                    else if (motors[slot].active) motors[slot].tick(now_ms(), emit(slot));
                }
            if (any) reported_unmapped = -1;
            else report_unmapped(messages);
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            latest = sampled;
        }
        for (const auto& message : messages) say(message);
    }
};

Controllers::Controllers(unsigned slots, Log log) : impl_(std::make_unique<Impl>()) {
    if (slots < 1 || slots > max_slots) throw std::invalid_argument("controllers: 1 to 4 slots");
    impl_->slots = slots;
    impl_->log = std::move(log);
    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0)
        throw std::runtime_error(std::string("SDL game controllers: ") + SDL_GetError());
}

Controllers::~Controllers() {
    stop_rumble();
    for (SDL_GameController* controller : impl_->open)
        if (controller) SDL_GameControllerClose(controller);
    SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
}

void Controllers::update() { impl_->update(); }

Gamepad Controllers::state(unsigned slot) const {
    if (slot >= impl_->slots) return {};
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->latest[slot];
}

unsigned Controllers::slots() const noexcept { return impl_->slots; }

void Controllers::rumble(unsigned slot, bool enabled) {
    if (slot >= impl_->slots || impl_->stopping.load(std::memory_order_relaxed)) return;
    bool unsupported = false;
    {
        std::lock_guard<std::mutex> lock(impl_->motor_mutex);
        if (!impl_->open[slot] || impl_->stopping.load(std::memory_order_relaxed)) return;
        auto& motor = impl_->motors[slot];
        const bool was_unsupported = motor.unsupported;
        motor.command(enabled, enabled && !motor.active && !motor.unsupported ? Impl::now_ms() : 0, impl_->emit(slot));
        unsupported = !was_unsupported && motor.unsupported;
    }
    if (unsupported) impl_->say("Controller " + std::to_string(slot + 1) + ": rumble unavailable");
}

void Controllers::stop_rumble() {
    impl_->stopping.store(true, std::memory_order_relaxed);
    // The quit watcher cannot block on a guest wedged in SDL.
    std::unique_lock<std::mutex> lock(impl_->motor_mutex, std::try_to_lock);
    if (!lock.owns_lock()) return;
    for (unsigned slot = 0; slot < impl_->slots; ++slot) impl_->motors[slot].stop(impl_->emit(slot));
}

}
