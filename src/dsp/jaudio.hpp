#pragma once

#include "starlet/dsp/microcode.hpp"

#include <memory>

namespace starlet::dsp {

// Luigi's Mansion's early JAudio microcode (jaudio_early.cpp).
std::unique_ptr<Microcode> create_jaudio_early(Host&, const Options&);
// JASystem microcode as Super Mario Sunshine uploads it (jasystem.cpp).
std::unique_ptr<Microcode> create_jasystem(Host&, const Options&);

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
void logf(Host&, const char* format, ...);

} // namespace starlet::dsp
