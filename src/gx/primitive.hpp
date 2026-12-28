#pragma once

#include "starlet/gx/vertex.hpp"

#include <cstddef>
#include <cstdint>

namespace starlet::gx {

// False when n does not fit the primitive.
bool primitive_size(std::uint8_t primitive, std::size_t n, Topology& topology, std::size_t& count);

} // namespace starlet::gx
