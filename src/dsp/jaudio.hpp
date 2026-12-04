#pragma once

#include "starlet/dsp/microcode.hpp"

#include <memory>

namespace starlet::dsp {

// Luigi's Mansion's early JAudio microcode (jaudio_early.cpp).
std::unique_ptr<Microcode> create_jaudio_early(Host&, const Options&);
// JASystem microcode as Super Mario Sunshine uploads it (jasystem.cpp).
std::unique_ptr<Microcode> create_jasystem(Host&, const Options&);
// The later JASystem microcode: The Wind Waker's or Pikmin 2's, by IRAM hash (jasystem_later.cpp).
std::unique_ptr<Microcode> create_jasystem_later(Host&, std::uint32_t hash, const Options&);
// The SDK's AX microcode (ax.cpp).
std::unique_ptr<Microcode> create_ax(Host&, const Options&);

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
void logf(Host&, const char* format, ...);

} // namespace starlet::dsp
