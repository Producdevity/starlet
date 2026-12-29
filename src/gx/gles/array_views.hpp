#pragma once

#include "starlet/gx/vertex.hpp"

#include <array>
#include <cstdint>

namespace starlet::gx::gl {

// Every draw of a frame reads the same few arrays, so their views are kept while the write epoch holds.
class ArrayViews {
public:
    MemoryArrayView of(MemoryReader& memory, std::uint32_t base) {
        const auto epoch = memory.write_epoch();
        if (!epoch) return memory.array_view(base);
        auto& slot = slots_[(base >> 4) % slots_.size()];
        if (slot.epoch == epoch && slot.base == base) return slot.view;
        slot.view = memory.array_view(base);
        slot.base = base;
        slot.epoch = memory.write_epoch();
        return slot.view;
    }

private:
    struct Slot {
        std::uint32_t base = 0;
        std::uint64_t epoch = 0;
        MemoryArrayView view;
    };
    std::array<Slot, 64> slots_;
};
}
