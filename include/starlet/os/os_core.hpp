#pragma once

#include <cstddef>

// sdk/os.h is not included: a port can use this header beside its decompilation's SDK headers.
namespace starlet::sdk {
struct OSBootInfo;
}

namespace starlet::os {

struct OsConfig {
    char game_id[6] = {};  // The game code and maker code.
    // Physical 0x0000-0x3100, if the port maps it for the game: gets the boot block and the clocks.
    void* low_memory = nullptr;
};

// Sets up what the IPL and OSInit leave for main(). Call after set_arena.
void initialize_os(const OsConfig& config);

starlet::sdk::OSBootInfo* boot_info_block();

// Prints OSReport text to stdout. Crash reports have it either way.
void set_game_log(bool print);

// Called for CPU writes the GX may read: DCStoreRange and DCFlushRange, and report_cpu_write.
using CpuWriteObserver = void (*)(const void* data, std::size_t bytes);
void set_cpu_write_observer(CpuWriteObserver);
// DMA engines (disc, ARAM, card, THP) call this after they write game memory.
void report_cpu_write(const void* data, std::size_t bytes);

// Every host transfer calls before_dma_read or before_dma_write first, so a renderer can write back
// or drop results it keeps on the GPU. The observer may wait for the GPU and GL threads: callers must
// not hold a lock those threads take.
using DmaObserver = void (*)(const void* data, std::size_t bytes, bool write);
void set_dma_observer(DmaObserver);
void before_dma_read(const void* data, std::size_t bytes);
void before_dma_write(void* data, std::size_t bytes);

// OSResetSystem calls it. It must exit or restart: OSResetSystem ends the process if it returns.
using ResetObserver = void (*)(int reset, unsigned code, bool force_menu);
void set_reset_observer(ResetObserver);

}
