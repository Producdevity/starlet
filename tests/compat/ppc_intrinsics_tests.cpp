#include "starlet/compat/ppc_intrinsics.h"

#include <cstdint>
#include <cstdio>

namespace {
int failures = 0;

void equal(std::uint32_t actual, std::uint32_t expected, const char* what) {
    if (actual != expected) std::printf("FAIL %s: %08x, expected %08x\n", what, actual, expected), ++failures;
}
} // namespace

int main() {
    volatile float negative = -0.25f, positive = 0.25f;
    equal(__rlwimi(0xFF000000u, 1024.0f * negative, 0, 21, 31), 0xFF000700u, "a negative float keeps its low bits");
    equal(__rlwimi(0, 1024.0f * negative, 11, 10, 20), 0x00380000u, "also when it is shifted");
    equal(__rlwimi(0xFF000000u, 1024.0f * positive, 0, 21, 31), 0xFF000100u, "a positive float");
    equal(__rlwinm(1024.0f * negative, 0, 21, 31), 0x700u, "rlwinm");
    volatile std::uint32_t high = 0x80000001u;
    equal(__rlwimi(0, high, 1, 0, 31), 0x00000003u, "rotation of a value with the top bit set");
    equal(__rlwimi(0, high, 0, 0, 31), 0x80000001u, "no rotation");
    equal(__rlwimi(0xFFFFFFFFu, 0, 0, 28, 3), 0x0FFFFFF0u, "a mask that wraps around");
    return failures != 0;
}
