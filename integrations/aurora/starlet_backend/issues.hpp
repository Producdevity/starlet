#pragma once

#include <cstdint>
#include <string_view>

namespace starlet::gx {
class State;
}

namespace aurora::starlet_backend::issues {

// Logs problems that can change the picture as "[starlet-issue] HH:MM:SS frame N: kind". A kind logs when it first
// happens and when it returns after a quiet stretch.
enum class Occurrence { quiet, first, returned };
// Says whether to log this occurrence, so that frequent callers format the detail only then.
Occurrence note(std::string_view kind);
void write(std::string_view kind, Occurrence when, const starlet::gx::State* state = nullptr,
           std::string_view detail = {});
inline void report(std::string_view kind, const starlet::gx::State* state = nullptr, std::string_view detail = {}) {
    if (const auto when = note(kind); when != Occurrence::quiet) {
        write(kind, when, state, detail);
    }
}
void set_frame(std::uint64_t frame);

} // namespace aurora::starlet_backend::issues
