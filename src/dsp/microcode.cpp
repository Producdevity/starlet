#include "starlet/dsp/microcode.hpp"

#include "jaudio.hpp"

#include <cstdarg>
#include <cstdio>

namespace starlet::dsp {

bool Host::dma_from_dsp(std::uint32_t address, const std::uint16_t* words, std::uint32_t count) {
    std::uint8_t* p = main_memory(address, count * 2);
    if (!p) return false;
    for (std::uint32_t i = 0; i < count; ++i) {
        p[i * 2] = static_cast<std::uint8_t>(words[i] >> 8);
        p[i * 2 + 1] = static_cast<std::uint8_t>(words[i]);
    }
    return true;
}

std::uint32_t microcode_hash(const std::uint8_t* iram, std::uint32_t size) {
    std::uint32_t h = 2166136261u;
    for (std::uint32_t i = 0; i < size; ++i) {
        h ^= iram[i];
        h *= 16777619u;
    }
    return h;
}

std::unique_ptr<Microcode> create_microcode(std::uint32_t hash, Host& host, const Options& options) {
    switch (hash) {
    case kJaudioEarlyHash: return create_jaudio_early(host, options);
    case kJasystemHash: return create_jasystem(host, options);
    default: return nullptr;
    }
}

void logf(Host& host, const char* format, ...) {
    char line[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof line, format, args);
    va_end(args);
    host.log(line);
}

} // namespace starlet::dsp
