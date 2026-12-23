// The Wii's disc drive. Commands after WiiBrew's /dev/di page.
#include "kernel.hpp"

#include <algorithm>
#include <vector>

namespace starlet::ios {
namespace {

// IOS returns kDiSecurityError itself, for a bad argument.
constexpr std::int32_t kDiOk = 1, kDiError = 2, kDiSecurityError = 0x20;
constexpr std::uint32_t kInvalidCommand = 0x052000, kBlockOutOfRange = 0x052100;
constexpr std::uint32_t kDiscInCoverClosed = 2;

enum DriveCommand : std::uint32_t {
    kDiInquiry = 0x12,
    kDiReadDiskId = 0x70,
    kDiRead = 0x71,
    kDiGetCoverRegister = 0x7A,
    kDiNotifyReset = 0x7E,
    kDiClearCoverInterrupt = 0x86,
    kDiGetCoverStatus = 0x88,
    kDiReset = 0x8A,
    kDiOpenPartition = 0x8B,
    kDiClosePartition = 0x8C,
    kDiUnencryptedRead = 0x8D,
    kDiEnableDvdVideo = 0x8E,
    kDiGetStatusRegister = 0x95,
    kDiGetControlRegister = 0x96,
    kDiReportKey = 0xA4,
    kDiSeek = 0xAB,
    kDiReadDiskBca = 0xDA,
    kDiRequestError = 0xE0,
    kDiStopMotor = 0xE3,
    kDiAudioBufferConfig = 0xE4,
};

class Drive final : public Handle {
public:
    Result ioctl(const Request& r) override {
        const std::uint32_t in = r.arg[1], out = r.arg[3], out_size = r.arg[4];
        const std::uint32_t command = load32(in) >> 24;
        switch (command) {
        case kDiInquiry: {
            // Revision, device code, release date.
            std::uint8_t info[32] = {0x00, 0x02, 0x00, 0x00, 0x20, 0x08, 0x08, 0x07};
            write_guest(out, info, std::min<std::uint32_t>(out_size, 32));
            return done(kDiOk);
        }
        case kDiReadDiskId: {
            std::uint8_t id[32];
            if (!disc_read(0, id, sizeof id) || !write_guest(out, id, std::min<std::uint32_t>(out_size, 32)))
                return done(kDiError);
            return done(kDiOk, 1000000);
        }
        case kDiRead:
        case kDiUnencryptedRead: {
            const std::uint32_t length = load32(in + 4);
            const std::uint64_t offset = std::uint64_t(load32(in + 8)) << 2;
            std::uint8_t* p = length <= out_size ? bytes(out, length) : nullptr;
            if (!p) {
                log("IOS: /dev/di read of %x bytes into %08x+%x refused\n", length, out, out_size);
                return done(kDiSecurityError);
            }
            host().before_write(out, length);
            const bool ok = command == kDiRead ? partition_read(offset, p, length) : disc_read(offset, p, length);
            if (!ok) {
                log("IOS: /dev/di read %llx+%x into %08x failed\n", (unsigned long long)offset, length, out);
                error_ = kBlockOutOfRange;
                return done(kDiError);
            }
            return done(kDiOk, read_time(offset, length));
        }
        case kDiRequestError:
            if (out_size >= 4) put32({out, out_size}, error_);
            error_ = 0;
            return done(kDiOk);
        case kDiReadDiskBca: {
            // A retail disc's burst cutting area is zero but for this byte, which games check.
            std::uint8_t bca[0x40] = {};
            bca[0x33] = 1;
            if (out_size < sizeof bca || !write_guest(out, bca, sizeof bca)) return done(kDiError);
            return done(kDiOk);
        }
        case kDiReportKey:
            // The SDK's disc check needs this refusal: a Wii drive has no DVD-Video commands.
            error_ = kInvalidCommand;
            return done(kDiError);
        case kDiGetCoverRegister:
        case kDiGetStatusRegister:
        case kDiGetControlRegister:
            if (out_size >= 4) put32({out, out_size}, 0);
            return done(kDiOk);
        case kDiGetCoverStatus:
            if (out_size >= 4) put32({out, out_size}, kDiscInCoverClosed);
            return done(kDiOk);
        case kDiNotifyReset:
        case kDiClearCoverInterrupt:
        case kDiReset:
        case kDiClosePartition:
        case kDiEnableDvdVideo:
        case kDiSeek:
        case kDiStopMotor:
        case kDiAudioBufferConfig:
            return done(kDiOk);
        default:
            log("IOS: /dev/di command %02x unknown\n", command);
            error_ = kInvalidCommand;
            return done(kDiError);
        }
    }
    Result ioctlv(const Request& r) override {
        const std::uint32_t command = r.in.empty() ? 0 : load32(r.in[0].address) >> 24;
        if (command == kDiOpenPartition) {
            const std::uint64_t partition = std::uint64_t(load32(r.in[0].address + 4)) << 2;
            const std::vector<std::uint8_t>& tmd = title().tmd;
            if (partition != title().partition) {
                log("IOS: /dev/di: partition at %llx not served\n", static_cast<unsigned long long>(partition));
                error_ = kBlockOutOfRange;
                return done(kDiError);
            }
            if (r.in[0].size < 0x20 || r.io.empty() || r.io[0].size < tmd.size() ||
                !write_guest(r.io[0].address, tmd.data(), static_cast<std::uint32_t>(tmd.size())))
                return done(kDiSecurityError);
            if (r.io.size() > 1) put32(r.io[1], 0);
            return done(kDiOk, 1000000);
        }
        log("IOS: /dev/di ioctlv %02x unknown\n", command);
        return done(kDiError);
    }

private:
    std::uint32_t error_ = 0;

    // Nanoseconds: a seek unless the read continues the last one, then about 3 MB/s.
    std::uint64_t read_time(std::uint64_t offset, std::uint32_t size) {
        std::uint64_t ns = 0;
        if (offset != head_) ns += (offset > head_ ? offset - head_ : head_ - offset) > 0x4000000 ? 120000000 : 60000000;
        ns += std::uint64_t(size) * 1000000000ull / 3000000ull;
        head_ = offset + size;
        return std::max<std::uint64_t>(ns, 50000);
    }
    std::uint64_t head_ = 0;
};

struct DriveService final : Service {
    std::unique_ptr<Handle> open(const std::string&, std::uint32_t, std::int32_t&) override {
        return std::make_unique<Drive>();
    }
};
DriveService drive_service;

} // namespace

void add_di() { add_service("/dev/di", &drive_service); }

} // namespace starlet::ios
