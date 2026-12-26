#pragma once

#include <cstddef>

namespace starlet::os {

// Per thread. Global new on a guest thread uses the game's heap; host threads and a host_allocation_scope use
// malloc. delete goes by address.
void set_guest_allocation(bool guest);
bool allocating_for_guest();

// Guest threads use malloc while ready() is false.
struct GameHeap {
    bool (*ready)() = nullptr;
    void* (*allocate)(std::size_t size) = nullptr;
    void (*release)(void* pointer) = nullptr;
};
void set_game_heap(GameHeap heap);

class host_allocation_scope {
public:
    host_allocation_scope();
    ~host_allocation_scope();
    host_allocation_scope(const host_allocation_scope&) = delete;
    host_allocation_scope& operator=(const host_allocation_scope&) = delete;

private:
    bool previous_;
};

}
