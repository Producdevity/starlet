// Request layout and error codes after WiiBrew's IOS pages.
#pragma once

#include "starlet/ios/ios.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace starlet::ios {

enum Command : std::uint32_t { kOpen = 1, kClose = 2, kRead = 3, kWrite = 4, kSeek = 5, kIoctl = 6, kIoctlv = 7, kReply = 8 };

constexpr std::int32_t kOk = 0, kEAccess = -1, kEExist = -2, kEInval = -4, kENoent = -6, kEMax = -5;

struct Vec {
    std::uint32_t address = 0, size = 0;   // physical
};

struct Request {
    std::uint32_t address = 0;   // physical
    std::uint32_t command = 0;
    std::int32_t fd = -1;
    std::uint32_t arg[5] = {};
    // ioctl: arg[0] number, arg[1]/arg[2] input, arg[3]/arg[4] output.
    // ioctlv: arg[0] number, then the vectors.
    std::vector<Vec> in, io;
};

// A pending result is finished later with complete().
struct Result {
    std::int32_t value = 0;
    std::uint64_t delay_ns = 0;
    bool pending = false;
};
inline Result done(std::int32_t value, std::uint64_t delay_ns = 0) { return {value, delay_ns, false}; }
inline Result later() { return {0, 0, true}; }

void complete(const Request&, std::int32_t value, std::uint64_t delay_ns = 0);

class Handle {
public:
    virtual ~Handle() = default;
    virtual Result read(const Request&) { return done(kEInval); }
    virtual Result write(const Request&) { return done(kEInval); }
    virtual Result seek(const Request&) { return done(kEInval); }
    virtual Result ioctl(const Request&) { return done(kEInval); }
    virtual Result ioctlv(const Request&) { return done(kEInval); }
    virtual void close() {}
};

class Service {
public:
    virtual ~Service() = default;
    // On null, error holds an IOS or FS error.
    virtual std::unique_ptr<Handle> open(const std::string& path, std::uint32_t mode, std::int32_t& error) = 0;
};

void add_service(const std::string& path, Service*);
// Serves every path outside /dev.
void set_file_service(Service*);

Host& host();
const Config& config();
#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
void log(const char* format, ...);
void schedule_in(std::uint64_t delay_ns, std::function<void()> run);
// False when unreadable. partition_read's offsets start at the DATA partition's boot.bin.
bool disc_read(std::uint64_t offset, void* destination, std::size_t size);
bool partition_read(std::uint64_t offset, void* destination, std::size_t size);

// Null when the range is outside RAM.
std::uint8_t* bytes(std::uint32_t physical, std::uint32_t size);
std::uint32_t load32(std::uint32_t physical);
void store32(std::uint32_t physical, std::uint32_t value);
// False if the vector is smaller than 4 bytes.
bool put32(const Vec&, std::uint32_t value);
// False when the string is outside RAM or has no NUL in its first max bytes.
bool string_at(std::uint32_t physical, std::uint32_t max, std::string& out);
// Calls Host::before_write first. False when the range is outside RAM.
bool write_guest(std::uint32_t physical, const void* data, std::uint32_t size);

const Title& title();

void add_es();
void add_fs(const std::string& nand);
void add_di();
void add_stm();
void add_bluetooth();

} // namespace starlet::ios
