#pragma once

#include <cstdint>

namespace starlet::ax {

// Always-on audio diagnostics (docs/SDK-services.md): "[audio]" lines on stderr and a ring with the last
// 10 s of output.

// Since the process started; the clock of the "[audio]" lines.
double diagnostics_seconds() noexcept;

// Empty keeps the clips off. A trailing slash is optional.
void set_diagnostics_directory(const char* directory);

// Writes audio-clip-<seconds>.wav and .txt, or audio-clip-exit.* when reason is "exit" (overwritten on
// every run). Blocks until they are written; false when nothing was.
bool save_audio_clip(const char* reason);

// On a worker thread. A request while one runs is dropped.
void request_audio_clip(const char* reason);

}
