#pragma once

#include "starlet/gx/gles/direct.hpp"

namespace aurora::starlet_backend {
inline void configure_direct(starlet::gx::GlesDirectLimits& direct) {
  direct.shading = starlet::gx::DirectShading::fast;
  // Aurora's own renderer clips at the viewport; game scissors may reach past it.
  direct.guard_band = starlet::gx::GuardBand::clip_to_viewport;
  // GLES viewports are whole pixels. Animal Crossing draws its inventory hand in a viewport
  // half a pixel off the grid; refusing it hides the hand.
  direct.fractional_viewport = starlet::gx::FractionalViewport::round;
}
} // namespace aurora::starlet_backend
