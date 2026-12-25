#pragma once

#include <string>
#include <vector>

// Builds every program the renderer generates outside draws, and those of the given lists, on the current GLES
// context. Returns 0 when all of them build.
int check_shaders(const std::vector<std::string>& lists);
