// The statistics must not use operator new: on the game's thread it is the game's heap.
#include "starlet/gx/sync_stats.hpp"

#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>

namespace {
unsigned allocations = 0;
}
void* operator new(std::size_t size) {
    ++allocations;
    if (void* p = std::malloc(size)) return p;
    std::abort();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

int main() {
    namespace stats = starlet::gx::sync_stats;
    setenv("STARLET_GX_SYNC_STATS", "1", 1);
    const std::string state = "a state whose name does not fit in the string itself=1";
    const unsigned before = allocations;
    {
        stats::Wait wait("a wait whose name does not fit in the string itself");
    }
    {
        stats::Task task("a task whose name does not fit in the string itself");
    }
    stats::tick("a counter whose name does not fit in the string itself");
    stats::state(state);
    if (!stats::enabled() || allocations != before) {
        std::fprintf(stderr, "sync_stats: enabled %d, %u allocations\n", stats::enabled(), allocations - before);
        return 1;
    }
}
