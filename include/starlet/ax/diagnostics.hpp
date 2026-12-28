#pragma once

#include <cstdint>

namespace starlet::ax {

// "[audio]" lines on stderr and a ring with the last 10 s of output. See docs/SDK-services.md.

// The clock of the "[audio]" lines, from the start of the process.
double diagnostics_seconds() noexcept;

// Empty keeps the clips off.
void set_diagnostics_directory(const char* directory);

// Writes audio-clip-<seconds>.wav and .txt, or audio-clip-exit.* when reason is "exit". Blocks until they are
// written; false when nothing was.
bool save_audio_clip(const char* reason);

// On a worker thread. A request while one runs is dropped.
void request_audio_clip(const char* reason);

}
