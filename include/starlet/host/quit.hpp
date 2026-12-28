#pragma once

#include <chrono>
#include <functional>

union SDL_Event;

namespace starlet::host {

// gptokeyb sends SIGKILL 3 s after the frontend's SIGTERM, so a port calls exit_now() within 1 s of the request.

// SIGTERM and SIGINT request the quit.
void install_quit_signals();

// Async-signal-safe.
void request_quit() noexcept;
bool quit_requested() noexcept;
// 0 when code requested the quit.
int quit_signal() noexcept;
// False on timeout.
bool wait_for_quit(std::chrono::milliseconds timeout);
void wait_for_quit();

// On the thread that owns SDL's events. SDL_QUIT also requests the quit.
void poll_events(const std::function<void(const SDL_Event&)>& handler = nullptr);

// In registration order, on the thread that calls exit_now. A flush must not wait for a thread that can
// itself call exit_now.
void on_quit(std::function<void()> flush);
// Runs the flushes once and ends the process without destructors.
[[noreturn]] void exit_now(int status);
// From another thread, in case the main loop stalls.
void exit_after_quit(std::chrono::milliseconds grace);

}
