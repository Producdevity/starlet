#pragma once

#include <cstddef>
#include <cstdint>

union SDL_Event;
namespace Rml {
class Context;
class RenderInterface;
} // namespace Rml

// Draws Aurora's GX commands with Starlet's OpenGL ES renderer when AURORA_RENDERER=starlet is set. On upstream trees
// the bridge owns the GL context and presents. In the GLES fork Aurora's render worker owns it and calls present().
namespace aurora::starlet_backend {

bool enabled() noexcept;
// Main thread, from gx::fifo::drain.
void process(const std::uint8_t* data, std::size_t size);
// Main thread, after the frame's last drain: submits its GL work and, on upstream trees, presents it (letterboxed 4:3).
void end_frame();
// GLES fork, render worker, in the frame's end callback. Leaves Aurora's GL state shadow invalid.
// False when nothing was drawn yet.
bool present(std::uint32_t target_framebuffer, std::uint32_t surface_width, std::uint32_t surface_height);
// Upstream tree, main thread, before the window is created with SDL_WINDOW_OPENGL. True when it asks for a stencil
// buffer.
bool set_gl_attributes();
// Upstream tree, main thread, after the window exists. False (and logged) without a context.
bool initialize();
// Before the window is destroyed.
void shutdown();
// Game thread, from GXPeekZ: the packed depth of the latest readback. False before the first one, and on trees without
// Aurora's depth snapshot command.
bool peek_depth(std::uint16_t x, std::uint16_t y, std::uint32_t& value);
// Main thread, before the first drain (VISetFrameBufferScale). 0.5 renders the EFB at half its width and height; other
// values are ignored.
void set_frame_buffer_scale(float scale);
// For decoding and recording drained buffers.
std::uint64_t feed_microseconds();
// Upstream tree, main thread, from Aurora's SDL event loop. True hides the event from the game.
bool overlay_event(union SDL_Event& event);
// Upstream tree with AURORA_ENABLE_RMLUI. Null when the bridge is off.
Rml::RenderInterface* rmlui_interface();
// Main thread, before end_frame: draws the context over the next presented frame in this window rectangle (pixels from
// the top left).
void rmlui_record(Rml::Context& context, int x, int y, int width, int height);
// Any thread: the game stored, flushed or invalidated this range of its data cache.
void note_write(const void* pointer, std::size_t size);
// Game thread, down to note_display_list.
// From GXLoadTexObj: the data pointer for the command stream. The stream is decoded when the frame's FIFO drains, so
// memory rewritten during the frame (a font's glyph page) is copied.
const void* texture_data(const void* data, std::size_t size);
// As the command that names the memory is written. use_texture takes the pointer texture_data returned.
void use_array(unsigned slot, const void* data, std::size_t size);
void use_texture(unsigned map, const void* data, std::uint32_t width, std::uint32_t height, std::uint32_t format,
                 bool mips);
void use_palette(const void* data, std::size_t size);
void use_copy_format(std::uint32_t width, std::uint32_t height, std::uint32_t format, bool mips);
void use_copy_destination(const void* data);
void drop_copy_destination(const void* data);
// Before GXCmd1u64 writes a pointer: J3D writes its array commands byte by byte.
void note_pointer_write();
// Before GXCallDisplayList copies the list into the FIFO, so draws from an unchanged list are recognised without
// reading its bytes.
void note_display_list(const void* data, std::size_t size);

} // namespace aurora::starlet_backend

extern "C" {
// For the game's DCStoreRange and DCFlushRange stubs.
void aurora_starlet_note_write(const void* pointer, unsigned size);
// Any thread: Aurora filled this range from the disc or ARAM. Ignored without a decode thread.
void aurora_starlet_note_loaded(const void* pointer, unsigned size);

// Game thread, after aurora_begin_frame and before the frame's first draw. The frame is not presented. Without
// a decode thread it is rendered only if it copies or reads the EFB or fills a segment, since later frames may sample the
// copy. With one, it needs aurora_starlet_commands_complete.
void aurora_starlet_skip_frame(void);
// Game thread, right before the frame's last GXDrawDone: no draw or copy follows in this frame. With a decode thread, a
// skipped frame that has not drained yet then drops its draws and copies, if the last drawn frame made the same copies.
// Until the next drawn frame, loads of a copy read the older one. Any other frame is drawn and presented.
void aurora_starlet_commands_complete(void);

enum { AURORA_STARLET_OPTION_TOGGLE = 0, AURORA_STARLET_OPTION_CHOICE = 1 };
// One row of the overlay menu. Strings are copied. The first option of a page creates it; add a page's options
// together, before the first presented frame. key and page_key use a-z, 0-9, _ and -, at most 32 characters.
typedef struct aurora_starlet_option {
    const char* page_key;
    const char* page_label;
    int type;
    const char* key;
    const char* label;
    const char* help;
    int default_value; // 0 or 1, or a choice's index; a saved value replaces it
    const char* const* choices;
    unsigned choice_count;
    // Runs when the option registers and on every change, on the GL thread or the main thread, with the overlay locked.
    // Return 0 to accept the value.
    int (*on_change)(int value, void* user);
    void* user;
} aurora_starlet_option;
// Any thread. False when the overlay is not built in.
int aurora_starlet_overlay_option(const aurora_starlet_option* option);
}
