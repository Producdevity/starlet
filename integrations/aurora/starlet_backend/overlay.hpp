#pragma once

union SDL_Event;
struct aurora_starlet_option;

// Performance overlay and settings menu (sbc-port-overlay). Without STARLET_WITH_OVERLAY every call
// does nothing.
namespace aurora::starlet_backend::overlay {

// GL thread, after the frame is drawn into the window and before the swap.
void frame(int width, int height);
// Main thread. True when the overlay used the event and the game must not see it.
bool event(const SDL_Event& event);
// GL thread, before the context is released.
void shutdown();
// Any thread; see aurora_starlet_overlay_option.
bool add_option(const struct ::aurora_starlet_option& option);

} // namespace aurora::starlet_backend::overlay
