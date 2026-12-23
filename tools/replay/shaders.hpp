#pragma once

#include <string>
#include <vector>

// Builds, on the current GLES context, every program the renderer generates outside draws, on both
// shading paths, and every program of the given lists. Returns 0 when all of them build.
int check_shaders(const std::vector<std::string>& lists);
