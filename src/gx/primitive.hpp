#pragma once

#include "starlet/gx/vertex.hpp"

#include <cstddef>
#include <cstdint>

namespace starlet::gx {

// The topology and index count n vertices of a GX primitive expand to. False when n does not fit it.
bool primitive_size(std::uint8_t primitive, std::size_t n, Topology& topology, std::size_t& count);

} // namespace starlet::gx
