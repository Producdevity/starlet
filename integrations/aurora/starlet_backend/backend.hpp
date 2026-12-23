#pragma once

#include <cstddef>
#include <cstdint>

union SDL_Event;
namespace Rml {
class Context;
class RenderInterface;
} // namespace Rml

// Draws Aurora's GX command stream with Starlet's OpenGL ES renderer when the environment sets
// AURORA_RENDERER=starlet. On upstream trees the bridge owns the GL context and presents; in the
// GLES fork Aurora's render worker owns it and calls present().
namespace aurora::starlet_backend {

bool enabled() noexcept;
// Main thread, from gx::fifo::drain: decodes and records one drained FIFO buffer.
void process(const std::uint8_t* data, std::size_t size);
// Main thread, after the frame's last drain: submits the frame's GL work and, on upstream trees,
// presents it (letterboxed 4:3).
void end_frame();
// GLES fork, render worker, in the frame's end callback. Leaves Aurora's GL state shadow invalid.
// False when nothing was drawn yet.
bool present(std::uint32_t target_framebuffer, std::uint32_t surface_width, std::uint32_t surface_height);
// Upstream tree, main thread, before the window is created with SDL_WINDOW_OPENGL. True when the
// attributes ask for a stencil buffer.
bool set_gl_attributes();
// Upstream tree, main thread, after the window exists. False (and logged) without a context.
bool initialize();
// Call before the window is destroyed.
void shutdown();
// Game thread, from GXPeekZ: the packed depth as of the latest readback that arrived. False before
// the first one, and on trees without Aurora's depth snapshot command.
bool peek_depth(std::uint16_t x, std::uint16_t y, std::uint32_t& value);
// Main thread, before the first drain (VISetFrameBufferScale). 0.5 renders the EFB at half its
// width and height; other values change nothing.
void set_frame_buffer_scale(float scale);
// Spent decoding and recording drained buffers so far.
std::uint64_t feed_microseconds();
// Upstream tree, main thread, from Aurora's SDL event loop. True when the performance overlay used
// the event, so the game must not see it.
bool overlay_event(const union SDL_Event& event);
// Upstream tree with AURORA_ENABLE_RMLUI. Null when the bridge is off.
Rml::RenderInterface* rmlui_interface();
// Main thread, before end_frame: the context is drawn over the game frame at the next present, in
// this window rectangle (pixels from the top left).
void rmlui_record(Rml::Context& context, int x, int y, int width, int height);
// Any thread: the game stored, flushed or invalidated this range of its data cache.
void note_write(const void* pointer, std::size_t size);
// Game thread, from GXLoadTexObj: the data pointer the command stream should carry. The stream is
// decoded only when the frame's FIFO drains, so memory rewritten during the frame (a font's glyph
// page) is copied for each draw to read it as it was when loaded.
const void* texture_data(const void* data, std::size_t size);
// Game thread, before GXCallDisplayList copies the list into the FIFO: draws from an unchanged list
// are then recognised without reading their bytes.
void note_display_list(const void* data, std::size_t size);

} // namespace aurora::starlet_backend

extern "C" {
// The game's DCStoreRange and DCFlushRange stubs call this.
void aurora_starlet_note_write(const void* pointer, unsigned size);

// Opt-in. Game thread, after aurora_begin_frame and before the frame's first draw: the frame is not
// presented, and not rendered either unless it copies or reads the EFB or fills a segment, since
// later frames may sample the copy.
void aurora_starlet_skip_frame(void);

enum { AURORA_STARLET_OPTION_TOGGLE = 0, AURORA_STARLET_OPTION_CHOICE = 1 };
// One row of the overlay menu. Strings are copied. The first option of a page creates it, and a
// page's options must be added together, before the first presented frame; later ones are refused.
// key and page_key use a-z, 0-9, _ and -, at most 32 characters.
typedef struct aurora_starlet_option {
  const char* page_key;
  const char* page_label;
  int type;
  const char* key;
  const char* label;
  const char* help;
  int default_value; // A toggle's 0 or 1, or a choice's index; a saved value replaces it.
  const char* const* choices;
  unsigned choice_count;
  // Runs when the option registers (with the saved or default value) and on every change, on the
  // GL thread or the main thread, with the overlay locked. Return 0 to accept the value.
  int (*on_change)(int value, void* user);
  void* user;
} aurora_starlet_option;
// Any thread. False when the overlay is not built in.
int aurora_starlet_overlay_option(const aurora_starlet_option* option);
}
