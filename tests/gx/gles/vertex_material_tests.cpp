#include "../../../src/gx/gles/vertex_material_mask.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>

int main() {
    using starlet::gx::detail::VertexMaterialMask;

    for (unsigned n = 0; n < 256; ++n) {
        const std::array<std::uint8_t, 4> material{{std::uint8_t(n), std::uint8_t(n ^ 83), std::uint8_t(255 - n), std::uint8_t(n ^ 240)}};
        for (unsigned mode = 0; mode < 4; ++mode) {
            const bool rgb = mode & 1, alpha = mode & 2;
            const VertexMaterialMask mask(material, rgb, alpha);
            for (unsigned source_kind = 0; source_kind < 3; ++source_kind) {
                std::array<std::uint8_t, 8> source{{0xcc, 99, 4, 254, 15, 0xcc, 0xcc, 0xcc}};
                if (source_kind == 1) std::memcpy(source.data() + 3, material.data(), 4);
                const auto* input = source_kind < 2 ? source.data() + 1 + source_kind * 2 : nullptr;
                std::array<std::uint8_t, 8> expected, actual;
                expected.fill(0xc7);
                actual.fill(0xc7);
                if (input) std::memcpy(expected.data() + 1, input, 4);
                else std::memset(expected.data() + 1, 255, 4);
                if (rgb) std::memcpy(expected.data() + 1, material.data(), 3);
                if (alpha) expected[4] = material[3];
                mask.store(actual.data() + 1, input);
                if (expected != actual) {
                    std::fprintf(stderr, "material %u mode %u source %u differs\n", n, mode, source_kind);
                    return 1;
                }
            }
        }
    }
    return 0;
}
