#pragma once

// Aurora's own headers, found through its lib/ on the include path.
#include "aurora_commands.hpp"

#include "dolphin/os/internal.hpp"
#include "gfx/frame.hpp"
#include "gx/fifo.hpp"
#include "gx/gx.hpp"
#include "internal.hpp"
#include "logging.hpp"

#if STARLET_AURORA_UPSTREAM
#include "window.hpp"
#else
#include "gfx/render_worker.hpp"
#include "gl/gl_core.hpp"
#include "gl/state.hpp"
#include "webgpu/gpu.hpp"
#endif
