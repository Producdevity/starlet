#pragma once

#include <cstddef>
#include <cstdint>

namespace starlet::os {

// Game memory must lie below 4 GiB, because games keep pointers in 32 bits. See docs/OS-and-GX-FIFO.md.

// GX copy and TLUT registers hold 21 bits of address >> 5, so their memory must lie in this much of the window.
inline constexpr std::uint32_t gx_window_size = std::uint32_t{1} << 26;

// Physical address p is native address window_base + p, except in the executable image.
struct MemoryMap {
    std::uintptr_t window_base = 0;
};
// Call before set_arena, map_fixed and set_stack_pool.
void set_memory_map(MemoryMap map);
const MemoryMap& memory_map();
// The native range that the image's physical addresses would name without that exception. Nothing may be mapped
// there. Empty when the two are the same.
void image_alias(std::uintptr_t& begin, std::uintptr_t& end);

std::uint32_t native_to_physical(const void* pointer);

struct Arena {
    std::uint8_t* base = nullptr;
    std::size_t size = 0;
};
// Call once, before the game starts.
Arena set_arena(void* base, std::size_t size);
const Arena& arena();

// Zeroed memory for a region the game addresses directly. Throws when the address is taken.
void* map_fixed(std::uintptr_t address, std::size_t size, const char* what);

// Maps the pool at the first free hint that ends below limit. Call before the first allocate_stack.
void set_stack_pool(std::size_t size, std::uintptr_t limit, const std::uintptr_t* hints, std::size_t hint_count);
// Each stack has a guard page below it.
void* allocate_stack(std::size_t size);
// No thread may run on it.
void release_stack(void* stack, std::size_t size);

// address: a pointer, or a physical or uncached address. Null outside game memory.
void* hardware_to_native(std::uint32_t address, std::size_t size);
// Does not check the range.
void* physical_to_native(std::uint32_t address);

bool game_visible(const void* pointer, std::size_t size);
void image_range(std::uintptr_t& begin, std::uintptr_t& end);

}
