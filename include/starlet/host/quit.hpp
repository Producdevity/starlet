#pragma once

#include <chrono>
#include <functional>

union SDL_Event;

namespace starlet::host {

// The frontend sends SIGTERM and gptokeyb sends SIGKILL 3 s later. A port checks quit_requested() in
// its main loop and calls exit_now() within 1 s of the request.

// SIGTERM and SIGINT request the quit. Once per process, before or after SDL_Init.
void install_quit_signals();

// Async-signal-safe.
void request_quit() noexcept;
bool quit_requested() noexcept;
// 0 when code requested the quit.
int quit_signal() noexcept;
// False when timeout passes first.
bool wait_for_quit(std::chrono::milliseconds timeout);
void wait_for_quit();

// On the thread that owns SDL's events. SDL_QUIT requests the quit; every event goes to handler.
void poll_events(const std::function<void(const SDL_Event&)>& handler = nullptr);

// exit_now runs the flushes in registration order, on whichever thread calls it. A flush must lock
// what it writes and must not wait for a thread that can itself call exit_now.
void on_quit(std::function<void()> flush);
// Runs the flushes once and ends the process without destructors. A second caller waits.
[[noreturn]] void exit_now(int status);
// Calls exit_now(0) from another thread, grace after a quit request, in case the main loop stalls.
void exit_after_quit(std::chrono::milliseconds grace);

}
