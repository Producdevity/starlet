#ifndef STARLET_COMPAT_BIG_ENDIAN_H
#define STARLET_COMPAT_BIG_ENDIAN_H

/* Game files stay big-endian in memory, because the GX reads them in place. Structs that overlay
 * file data declare their multi-byte fields with BE<T>. */

#ifdef __cplusplus

#include <stdint.h>
#include <string.h>
#include <type_traits>

namespace starlet_compat {

template <unsigned Size> struct BeWord;
template <> struct BeWord<1> { typedef uint8_t type; static constexpr type swap(type v) { return v; } };
template <> struct BeWord<2> { typedef uint16_t type; static constexpr type swap(type v) { return __builtin_bswap16(v); } };
template <> struct BeWord<4> { typedef uint32_t type; static constexpr type swap(type v) { return __builtin_bswap32(v); } };
template <> struct BeWord<8> { typedef uint64_t type; static constexpr type swap(type v) { return __builtin_bswap64(v); } };

template <typename T> constexpr T swap_bytes(T value)
{
    typedef BeWord<sizeof(T)> W;
    return __builtin_bit_cast(T, W::swap(__builtin_bit_cast(typename W::type, value)));
}

template <typename T> constexpr T from_big_endian(T stored) { return swap_bytes(stored); }
template <typename T> constexpr T to_big_endian(T value) { return swap_bytes(value); }

} // namespace starlet_compat

template <typename T>
struct BE {
    static_assert(std::is_arithmetic<T>::value || std::is_enum<T>::value, "BE<T> holds numbers");
    T raw;

    operator T() const { return starlet_compat::from_big_endian(raw); }
    T value() const { return starlet_compat::from_big_endian(raw); }
    BE& operator=(T v)
    {
        raw = starlet_compat::to_big_endian(v);
        return *this;
    }
    BE& operator+=(T v) { return *this = T(value() + v); }
    BE& operator-=(T v) { return *this = T(value() - v); }
    BE& operator*=(T v) { return *this = T(value() * v); }
    BE& operator/=(T v) { return *this = T(value() / v); }
    BE& operator|=(T v) { return *this = T(value() | v); }
    BE& operator&=(T v) { return *this = T(value() & v); }
    BE& operator^=(T v) { return *this = T(value() ^ v); }
    BE& operator<<=(int v) { return *this = T(value() << v); }
    BE& operator>>=(int v) { return *this = T(value() >> v); }
    BE& operator++() { return *this = T(value() + 1); }
    BE& operator--() { return *this = T(value() - 1); }
    T operator++(int)
    {
        T old = value();
        *this = T(old + 1);
        return old;
    }
    T operator--(int)
    {
        T old = value();
        *this = T(old - 1);
        return old;
    }
};

/* An element of a constant table that the game reads as file data. */
template <typename T>
struct BETable : BE<T> {
    constexpr BETable(T value) : BE<T>{starlet_compat::to_big_endian(value)} { }
};
static_assert(sizeof(BETable<int>) == sizeof(int), "table elements keep the word size");

typedef BE<uint16_t> BEu16;
typedef BE<int16_t> BEs16;
typedef BE<uint32_t> BEu32;
typedef BE<int32_t> BEs32;
typedef BE<float> BEf32;

/* A native pointer the game keeps in a 32-bit slot of file data. Game memory lies below 4 GiB. */
template <typename T>
struct Ptr32 {
    uint32_t raw;

    operator T*() const { return reinterpret_cast<T*>(static_cast<uintptr_t>(raw)); }
    T* get() const { return *this; }
    T* operator->() const { return *this; }
    Ptr32& operator=(T* pointer)
    {
        raw = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pointer));
        return *this;
    }
};

/* A 32-bit slot that the game relocates in place: a big-endian file offset, then a big-endian
 * pointer. Game memory lies below 4 GiB. */
template <typename T>
struct BEPtr {
    uint32_t raw;

    uint32_t address() const { return starlet_compat::from_big_endian(raw); }
    operator T*() const { return reinterpret_cast<T*>(static_cast<uintptr_t>(address())); }
    T* operator->() const { return *this; }
    template <typename U> explicit operator U*() const { return reinterpret_cast<U*>(static_cast<uintptr_t>(address())); }
    explicit operator uint32_t() const { return address(); }
    explicit operator int32_t() const { return static_cast<int32_t>(address()); }
    explicit operator bool() const { return raw != 0; }
    BEPtr& operator=(T* pointer)
    {
        raw = starlet_compat::to_big_endian(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pointer)));
        return *this;
    }
};
static_assert(sizeof(BEPtr<int>) == 4, "an address slot is 32 bits");

/* address may be unaligned. */
template <typename T> inline T read_be(const void* address)
{
    T stored;
    memcpy(&stored, address, sizeof stored);
    return starlet_compat::from_big_endian(stored);
}

template <typename T> inline void write_be(void* address, T value)
{
    T stored = starlet_compat::to_big_endian(value);
    memcpy(address, &stored, sizeof stored);
}

#endif

#endif
