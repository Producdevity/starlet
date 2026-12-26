#pragma once

#include <cstddef>

// Without sdk/os.h, so a port can use this header beside its decompilation's SDK headers.
namespace starlet::sdk {
struct OSBootInfo;
}

namespace starlet::os {

struct OsConfig {
    char game_id[6] = {};  // The game code and maker code.
    // Physical 0x0000-0x3100, if the port maps it. Gets the boot block and the clocks.
    void* low_memory = nullptr;
};

// What the IPL and OSInit leave for main(). Call after set_arena.
void initialize_os(const OsConfig& config);

starlet::sdk::OSBootInfo* boot_info_block();

// OSReport text to stdout. Crash reports have it either way.
void set_game_log(bool print);

// DCStoreRange, DCFlushRange and report_cpu_write.
using CpuWriteObserver = void (*)(const void* data, std::size_t bytes);
void set_cpu_write_observer(CpuWriteObserver);
// For DMA engines, after they write game memory.
void report_cpu_write(const void* data, std::size_t bytes);

// Called before every host transfer, so a renderer can write back or drop what it keeps on the GPU. The observer
// may wait for the GPU and GL threads: callers must not hold a lock those threads take.
using DmaObserver = void (*)(const void* data, std::size_t bytes, bool write);
void set_dma_observer(DmaObserver);
void before_dma_read(const void* data, std::size_t bytes);
void before_dma_write(void* data, std::size_t bytes);

// Must exit or restart: OSResetSystem ends the process if it returns.
using ResetObserver = void (*)(int reset, unsigned code, bool force_menu);
void set_reset_observer(ResetObserver);

}
