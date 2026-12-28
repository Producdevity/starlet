#pragma once

#include <cstddef>
#include <cstdint>

namespace starlet::ar {

// ARAM's contents, for a DSP model.
std::uint8_t* memory();
std::size_t bytes();

// Called on the posting thread after each transfer into ARAM, with the bytes it now holds.
using WriteObserver = void (*)(std::uint32_t address, const std::uint8_t* data, std::uint32_t size);
void observe_writes(WriteObserver);

}
