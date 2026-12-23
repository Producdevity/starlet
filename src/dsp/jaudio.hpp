#pragma once

#include "starlet/dsp/microcode.hpp"

#include <cstdint>
#include <memory>

namespace starlet::dsp {

std::unique_ptr<Microcode> create_jaudio_early(Host&, std::uint32_t hash, const Options&);
std::unique_ptr<Microcode> create_jasystem(Host&, const Options&);
std::unique_ptr<Microcode> create_jasystem_later(Host&, std::uint32_t hash, const Options&);
std::unique_ptr<Microcode> create_ax(Host&, std::uint32_t hash, const Options&);
std::unique_ptr<Microcode> create_ax_wii(Host&, const Options&);

// The JASystem protocols' task mails (DCD1xxxx), the CPU's action after a frame end (CDD1xxxx) and
// the commands they share.
constexpr std::uint16_t kTaskSync = 4, kTaskFrameEnd = 5, kActionContinue = 3;
constexpr std::uint32_t kJasystemSetup = 1, kJasystemRender = 2;
inline void send_task(Host& host, std::uint16_t low) { host.send_mail(0xDCD10000u | low, true); }
inline void send_audio(Host& host, std::uint16_t low) { host.send_mail(0xF3550000u | low, false); }

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
void logf(Host&, const char* format, ...);

} // namespace starlet::dsp
