#pragma once

#include "aurora_commands.hpp"

#include <memory>

// RmlUi renders into a recording on the main thread, and the GL thread draws it over the game frame. See
// docs/Aurora-integration.md for UI effects.
namespace aurora::starlet_backend::rmlui {

struct Frame;

#if STARLET_AURORA_UPSTREAM && defined(AURORA_ENABLE_RMLUI)
// Read once from AURORA_STARLET_UI_EFFECTS.
bool effects();
// Main thread, as frame_pending. Null when nothing was recorded since the last call.
std::shared_ptr<Frame> take_frame();
// True when a recorded frame has something to draw.
bool frame_pending();
// GL thread, down to shutdown_gl.
// Before the window's framebuffer is bound: renders the layers that do not read it.
void prepare(Frame& frame);
// After the game frame is drawn into the default framebuffer. Also frees what RmlUi has released.
void draw(Frame& frame, int surface_width, int surface_height);
// Before the context is released.
void shutdown_gl();
#else
inline bool effects() { return false; }
inline std::shared_ptr<Frame> take_frame() { return nullptr; }
inline bool frame_pending() { return false; }
inline void prepare(Frame&) {}
inline void draw(Frame&, int, int) {}
inline void shutdown_gl() {}
#endif

} // namespace aurora::starlet_backend::rmlui
