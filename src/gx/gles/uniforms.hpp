#pragma once

#include <GLES3/gl32.h>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <utility>
#include <vector>

namespace starlet::gx::gl {

// A program's uniform, sent only when its bytes change.
template <class T> struct UniformValue {
    GLint location = -1;
    T value{};
    bool set = false;
    bool update(const T& next) {
        if (location < 0 || (set && !std::memcmp(value.data(), next.data(), sizeof(T)))) return false;
        value = next;
        set = true;
        return true;
    }
};

// Leaves resized elements uninitialized: uniform blocks are always written whole.
template <class T> struct UninitializedAllocator : std::allocator<T> {
    template <class U> struct rebind {
        using other = UninitializedAllocator<U>;
    };
    UninitializedAllocator() = default;
    template <class U> UninitializedAllocator(const UninitializedAllocator<U>&) noexcept {}
    template <class U> void construct(U* p) noexcept { ::new (static_cast<void*>(p)) U; }
    template <class U, class... A> void construct(U* p, A&&... a) {
        ::new (static_cast<void*>(p)) U(std::forward<A>(a)...);
    }
};
using UniformBytes = std::vector<std::uint8_t, UninitializedAllocator<std::uint8_t>>;
}
