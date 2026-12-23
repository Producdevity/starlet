#pragma once

// IOS in host code. The port owns the IPC registers: it passes each request's physical address
// to submit(), and on Host::reply() calls write_reply() and raises the reply.

#include "starlet/disc/image.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace starlet::ios {

// Bits as in the Wii Remote's input reports.
namespace remote {
enum : std::uint16_t {
    kTwo = 0x0001, kOne = 0x0002, kB = 0x0004, kA = 0x0008, kMinus = 0x0010, kHome = 0x0080,
    kLeft = 0x0100, kRight = 0x0200, kDown = 0x0400, kUp = 0x0800, kPlus = 0x1000,
};
}
struct Remote {
    bool connected = false;
    std::uint16_t buttons = 0;
    bool shaking = false;
};

class Host {
public:
    virtual ~Host() = default;
    // Null when the range is outside MEM1 and MEM2.
    virtual std::uint8_t* memory(std::uint32_t physical, std::uint32_t size) = 0;
    // Called before IOS writes [address, address + size), as a DMA would.
    virtual void before_write(std::uint32_t, std::uint32_t) {}
    // delay_ns is console time; run must run on the thread that calls submit().
    virtual void schedule(std::uint64_t delay_ns, std::function<void()> run) = 0;
    // The request is finished. The port must deliver replies in order.
    virtual void reply(std::uint32_t request) = 0;
    virtual Remote remote(int) { return {}; }
    virtual void log(const char* line) = 0;
};

struct Title {
    std::uint64_t id = 0;
    std::uint16_t group = 0;
    std::uint64_t partition = 0;   // the DATA partition's disc offset
    std::vector<std::uint8_t> ticket, tmd;
    // The number of the IOS the title asks for, e.g. 53.
    std::uint32_t ios() const;
};
// Throws disc::DiscError when the disc has no readable DATA partition.
Title read_title(disc::DiscImage& image);

struct Config {
    std::string nand;                     // host folder
    Title title;
    disc::DiscImage* disc = nullptr;
    disc::GameVolume* volume = nullptr;   // the DATA partition
    int verbosity = 0;                    // 1: every request, 2: and its arguments
    bool trace_bluetooth = false;
};

// Creates missing NAND folders and system files (SYSCONF, setting.txt). Throws
// std::runtime_error when the folder cannot be used.
void start(Host&, Config);
// Drops every open descriptor and pending request. Callbacks the Host still holds do nothing.
void stop() noexcept;

void submit(std::uint32_t request);
void write_reply(std::uint32_t request);

// The paired Wii Remote's address, as in SYSCONF's BT.DINF.
constexpr std::uint8_t kRemoteAddress[6] = {0x00, 0x19, 0x1D, 0x52, 0x4D, 0x01};

} // namespace starlet::ios
