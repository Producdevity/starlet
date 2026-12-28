// Bluetooth controller at the HCI level with one paired Wii Remote, after WiiBrew's /dev/usb/oh1 and Wiimote
// pages and the Bluetooth core specification.
#include "kernel.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <optional>
#include <string>
#include <vector>

namespace starlet::ios {
namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint8_t kHostAddress[6] = {0x4D, 0x52, 0x1B, 0x9B, 0x19, 0x00}; // wire order
constexpr std::uint16_t kHandle = 0x0100;
constexpr std::uint16_t kAclMtu = 339, kAclPackets = 10;
constexpr char kRemoteName[] = "Nintendo RVL-CNT-01";
constexpr std::uint16_t kPsmSdp = 0x0001, kPsmControl = 0x0011, kPsmInterrupt = 0x0013;
constexpr std::uint16_t kSignallingCid = 0x0001;
constexpr std::uint64_t kReportNs = 5000000;
constexpr std::size_t kMaxQueued = 256;

enum Ioctlv : std::uint32_t { kControlTransfer = 0, kBulkTransfer = 1, kInterruptTransfer = 2 };
enum Endpoint : std::uint8_t { kEventIn = 0x81, kAclIn = 0x82, kAclOut = 0x02 };

enum HciCommand : std::uint16_t {
    kHciInquiry = 0x0401,
    kHciDisconnect = 0x0406,
    kHciAcceptConnectionRequest = 0x0409,
    kHciRejectConnectionRequest = 0x040A,
    kHciLinkKeyRequestReply = 0x040B,
    kHciLinkKeyRequestNegativeReply = 0x040C,
    kHciPinCodeRequestReply = 0x040D,
    kHciPinCodeRequestNegativeReply = 0x040E,
    kHciChangeConnectionPacketType = 0x040F,
    kHciAuthenticationRequested = 0x0411,
    kHciSetConnectionEncryption = 0x0413,
    kHciRemoteNameRequest = 0x0419,
    kHciReadRemoteSupportedFeatures = 0x041B,
    kHciReadRemoteVersionInformation = 0x041D,
    kHciReadClockOffset = 0x041F,
    kHciSniffMode = 0x0803,
    kHciExitSniffMode = 0x0804,
    kHciWriteLinkPolicySettings = 0x080D,
    kHciReset = 0x0C03,
    kHciWritePinType = 0x0C0A,
    kHciReadStoredLinkKey = 0x0C0D,
    kHciWriteStoredLinkKey = 0x0C11,
    kHciDeleteStoredLinkKey = 0x0C12,
    kHciWriteLocalName = 0x0C13,
    kHciReadLocalName = 0x0C14,
    kHciWritePageTimeout = 0x0C18,
    kHciReadScanEnable = 0x0C19,
    kHciWriteScanEnable = 0x0C1A,
    kHciWriteClassOfDevice = 0x0C24,
    kHciWriteAutomaticFlushTimeout = 0x0C28,
    kHciHostBufferSize = 0x0C33,
    kHciWriteLinkSupervisionTimeout = 0x0C37,
    kHciWriteInquiryScanType = 0x0C43,
    kHciWriteInquiryMode = 0x0C45,
    kHciWritePageScanType = 0x0C47,
    kHciReadLocalVersionInformation = 0x1001,
    kHciReadLocalSupportedFeatures = 0x1003,
    kHciReadBufferSize = 0x1005,
    kHciReadBdAddr = 0x1009,
    // Broadcom vendor commands the Wii's stack sends at start-up.
    kHciVendorFc4c = 0xFC4C,
    kHciVendorFc4f = 0xFC4F,
};

enum HciEvent : std::uint8_t {
    kEventInquiryComplete = 0x01,
    kEventConnectionComplete = 0x03,
    kEventConnectionRequest = 0x04,
    kEventDisconnectionComplete = 0x05,
    kEventAuthenticationComplete = 0x06,
    kEventRemoteNameRequestComplete = 0x07,
    kEventEncryptionChange = 0x08,
    kEventReadRemoteSupportedFeaturesComplete = 0x0B,
    kEventReadRemoteVersionInformationComplete = 0x0C,
    kEventCommandComplete = 0x0E,
    kEventCommandStatus = 0x0F,
    kEventRoleChange = 0x12,
    kEventNumberOfCompletedPackets = 0x13,
    kEventModeChange = 0x14,
    kEventReturnLinkKeys = 0x15,
    kEventLinkKeyRequest = 0x17,
    kEventReadClockOffsetComplete = 0x1C,
    kEventConnectionPacketTypeChanged = 0x1D,
};

constexpr std::uint8_t kHciUnknownCommandError = 0x01;
enum LinkType : std::uint8_t { kLinkTypeAcl = 1 };

enum L2capSignal : std::uint8_t {
    kL2capCommandReject = 1,
    kL2capConnectionRequest = 2,
    kL2capConnectionResponse = 3,
    kL2capConfigurationRequest = 4,
    kL2capConfigurationResponse = 5,
    kL2capDisconnectionRequest = 6,
    kL2capDisconnectionResponse = 7,
};
constexpr std::uint16_t kRejectNotUnderstood = 0;
constexpr std::uint16_t kConnectionPending = 1, kPsmNotSupported = 2;

enum HidHeader : std::uint8_t { kHidSetReport = 0x50, kHidInput = 0xA1, kHidOutput = 0xA2 };

enum RemoteReport : std::uint8_t {
    kOutRumble = 0x10,
    kOutLeds = 0x11,
    kOutReportMode = 0x12,
    kOutIrEnable = 0x13,
    kOutSpeakerEnable = 0x14,
    kOutStatusRequest = 0x15,
    kOutWriteMemory = 0x16,
    kOutReadMemory = 0x17,
    kOutSpeakerData = 0x18,
    kOutSpeakerMute = 0x19,
    kOutIrEnable2 = 0x1A,
    kInStatus = 0x20,
    kInMemoryData = 0x21,
    kInAcknowledge = 0x22,
    kInButtons = 0x30,
    kInButtonsAccel = 0x31,
    kInButtonsExt8 = 0x32,
    kInButtonsAccelIr12 = 0x33,
    kInButtonsExt19 = 0x34,
    kInButtonsAccelExt16 = 0x35,
    kInButtonsIr10Ext9 = 0x36,
    kInButtonsAccelIr10Ext6 = 0x37,
    kInExt21 = 0x3D,
    kInInterleaved1 = 0x3E,
    kInInterleaved2 = 0x3F,
};
enum MemoryError : std::uint8_t { kNoSuchRegister = 7, kNoSuchAddress = 8 };

void le16(Bytes& b, std::uint16_t v) {
    b.push_back(v & 0xFF);
    b.push_back(v >> 8);
}
std::uint16_t get_le16(const std::uint8_t* p) { return p[0] | (p[1] << 8); }
void append(Bytes& b, const std::uint8_t* p, std::size_t n) { b.insert(b.end(), p, p + n); }
void remote_wire_address(std::uint8_t out[6]) {
    for (int i = 0; i < 6; ++i) out[i] = kRemoteAddress[5 - i];
}

struct Channel {
    std::uint16_t psm = 0, local = 0, remote = 0;
    bool connected = false, we_configured = false, they_configured = false;
    bool open() const { return connected && we_configured && they_configured; }
};

class Bluetooth {
public:
    Result control(const Request& r) {
        if (r.in.size() < 6 || r.io.empty()) return done(kEInval);
        const std::uint8_t* p = bytes(r.io[0].address, r.io[0].size);
        if (!p || r.io[0].size < 3) return done(kEInval);
        command(get_le16(p), p + 3, std::min<std::uint32_t>(p[2], r.io[0].size - 3));
        return done(static_cast<std::int32_t>(r.io[0].size));
    }

    Result transfer(const Request& r) {
        if (r.in.empty() || r.io.empty()) return done(kEInval);
        const std::uint8_t* ep = bytes(r.in[0].address, 1);
        if (!ep) return done(kEInval);
        switch (*ep) {
        case kEventIn:
            if (config().trace_bluetooth) log("BT: event read posted (%zu queued)\n", events_.size());
            event_reads_.push_back(r);
            pump();
            return later();
        case kAclIn:
            acl_reads_.push_back(r);
            pump();
            return later();
        case kAclOut: {
            const std::uint8_t* p = bytes(r.io[0].address, r.io[0].size);
            if (!p) return done(kEInval);
            acl_out(p, r.io[0].size);
            return done(static_cast<std::int32_t>(r.io[0].size));
        }
        default: log("IOS: bluetooth endpoint %02x\n", *ep); return done(kEInval);
        }
    }

    void close() {
        for (auto* reads : {&event_reads_, &acl_reads_}) {
            for (const Request& r : *reads) complete(r, kEInval);
            reads->clear();
        }
    }

private:
    std::deque<Bytes> events_, acl_;
    std::deque<Request> event_reads_, acl_reads_;
    bool page_scan_ = false, connecting_ = false, connected_ = false;
    Channel control_, interrupt_, sdp_;
    std::uint16_t next_cid_ = 0x0040;
    std::uint8_t next_ident_ = 1;
    bool reporting_ = false;
    std::uint32_t dropped_ = 0;
    std::uint32_t report_run_ = 0;

    std::uint8_t mode_ = kInButtons, leds_ = 0;
    bool continuous_ = false, ir_ = false, speaker_ = false, motor_ = false;
    std::uint16_t last_buttons_ = 0xFFFF;
    std::uint32_t shake_phase_ = 0;
    std::array<std::uint8_t, 0x1700> eeprom_ = initial_eeprom();
    std::array<std::uint8_t, 0x100> speaker_regs_ = {}, ir_regs_ = {};

    static std::array<std::uint8_t, 0x1700> initial_eeprom() {
        std::array<std::uint8_t, 0x1700> e = {};
        // Accelerometer calibration, twice: zero g, low bits, one g, low bits, motor and volume,
        // checksum (sum + 0x55).
        const std::uint8_t cal[9] = {0x80, 0x80, 0x80, 0x00, 0x9A, 0x9A, 0x9A, 0x00, 0x40};
        for (std::uint32_t base : {0x16u, 0x20u}) {
            std::uint8_t sum = 0x55;
            for (int i = 0; i < 9; ++i) sum += e[base + i] = cal[i];
            e[base + 9] = sum;
        }
        return e;
    }

    void deliver(std::deque<Bytes>& queue, std::deque<Request>& reads) {
        while (!queue.empty() && !reads.empty()) {
            const Request r = reads.front();
            reads.pop_front();
            Bytes& b = queue.front();
            const std::uint32_t n = std::min<std::uint32_t>(b.size(), r.io[0].size);
            if (n < b.size()) log("IOS: bluetooth packet of %zu bytes cut to %u\n", b.size(), n);
            if (config().trace_bluetooth) log("BT: delivered %02x (%u bytes)\n", b[0], n);
            write_guest(r.io[0].address, b.data(), n);
            queue.pop_front();
            complete(r, static_cast<std::int32_t>(n));
        }
    }
    void pump() {
        deliver(events_, event_reads_);
        deliver(acl_, acl_reads_);
    }
    void enqueue(std::deque<Bytes>& queue, Bytes b) {
        if (queue.size() == kMaxQueued) {
            if (!dropped_++) log("IOS: bluetooth: nobody reads; dropping the oldest packets\n");
            queue.pop_front();
        }
        queue.push_back(std::move(b));
        pump();
    }

    void event(std::uint8_t code, const Bytes& params) {
        if (config().trace_bluetooth) log("BT: event %02x\n", code);
        Bytes b = {code, static_cast<std::uint8_t>(params.size())};
        b.insert(b.end(), params.begin(), params.end());
        enqueue(events_, std::move(b));
    }
    void command_complete(std::uint16_t opcode, Bytes ret) {
        Bytes p = {1};
        le16(p, opcode);
        p.insert(p.end(), ret.begin(), ret.end());
        event(kEventCommandComplete, p);
    }
    void command_status(std::uint16_t opcode, std::uint8_t status = 0) {
        Bytes p = {status, 1};
        le16(p, opcode);
        event(kEventCommandStatus, p);
    }
    Bytes handle_event(std::uint8_t status = 0) {
        Bytes p = {status};
        le16(p, kHandle);
        return p;
    }
    Bytes address_event(std::uint8_t status, bool remote) {
        Bytes p = {status};
        std::uint8_t a[6];
        remote_wire_address(a);
        append(p, remote ? a : kHostAddress, 6);
        return p;
    }
    static Bytes name_field() {
        Bytes n(248, 0);
        std::memcpy(n.data(), kRemoteName, sizeof kRemoteName - 1);
        return n;
    }

    void command(std::uint16_t opcode, const std::uint8_t* p, std::uint32_t n) {
        if (config().trace_bluetooth) {
            std::string text;
            char hex[4];
            for (std::uint32_t i = 0; i < n && i < 24; ++i)
                text += (std::snprintf(hex, sizeof hex, " %02x", p[i]), hex);
            log("BT: command %04x:%s\n", opcode, text.c_str());
        }
        switch (opcode) {
        case kHciReadLocalVersionInformation:
            command_complete(opcode, {0, 0x03, 0xA7, 0x40, 0x03, 0x0F, 0x00, 0x8F, 0x40});
            break;
        case kHciReadLocalSupportedFeatures:
            command_complete(opcode, {0, 0xFF, 0xFF, 0x8D, 0xFE, 0x9B, 0xF9, 0x00, 0x80});
            break;
        case kHciReadBufferSize: {
            Bytes r = {0};
            le16(r, kAclMtu);
            r.push_back(64);
            le16(r, kAclPackets);
            le16(r, 0);
            command_complete(opcode, r);
            break;
        }
        case kHciReadBdAddr: command_complete(opcode, address_event(0, false)); break;
        case kHciReadLocalName: {
            Bytes r = {0};
            Bytes name(248, 0);
            std::memcpy(name.data(), "Wii", 3);
            r.insert(r.end(), name.begin(), name.end());
            command_complete(opcode, r);
            break;
        }
        case kHciReadStoredLinkKey: {
            // The stack counts a remote as paired only when it has a key.
            Bytes keys = {1};
            std::uint8_t a[6];
            remote_wire_address(a);
            append(keys, a, 6);
            keys.insert(keys.end(), 16, 0);
            event(kEventReturnLinkKeys, keys);
            command_complete(opcode, {0, 0xFF, 0x00, 0x01, 0x00});
            break;
        }
        case kHciDeleteStoredLinkKey: command_complete(opcode, {0, 0, 0}); break;
        case kHciWriteStoredLinkKey: command_complete(opcode, {0, n ? p[0] : std::uint8_t(0)}); break;
        case kHciReadScanEnable: command_complete(opcode, {0, static_cast<std::uint8_t>(page_scan_ ? 2 : 0)}); break;
        case kHciWriteScanEnable:
            page_scan_ = n && (p[0] & 2);
            command_complete(opcode, {0});
            if (page_scan_ && !connected_ && !connecting_) {
                connecting_ = true;
                schedule_in(1000000000, [this] { request_connection(); });
            }
            break;
        case kHciAcceptConnectionRequest:
            command_status(opcode);
            if (n >= 7 && p[6] == 0)
                event(kEventRoleChange, [&] {
                    Bytes e = address_event(0, true);
                    e.push_back(0);
                    return e;
                }());
            connection_complete();
            break;
        case kHciRejectConnectionRequest:
            command_status(opcode);
            connecting_ = false;
            log("IOS: bluetooth: the stack refused the Wii Remote (reason %02x)\n", n >= 7 ? p[6] : 0);
            event(kEventConnectionComplete, [&] {
                Bytes e = {0x0F};
                le16(e, kHandle);
                std::uint8_t a[6];
                remote_wire_address(a);
                append(e, a, 6);
                e.push_back(kLinkTypeAcl);
                e.push_back(0);
                return e;
            }());
            break;
        case kHciDisconnect:
            command_status(opcode);
            disconnect(n >= 3 ? p[2] : 0x16);
            break;
        case kHciLinkKeyRequestReply:
        case kHciLinkKeyRequestNegativeReply:
            command_complete(opcode, address_event(0, true));
            if (opcode == kHciLinkKeyRequestReply) event(kEventAuthenticationComplete, handle_event());
            break;
        case kHciPinCodeRequestReply:
        case kHciPinCodeRequestNegativeReply: command_complete(opcode, address_event(0, true)); break;
        case kHciChangeConnectionPacketType: {
            command_status(opcode);
            Bytes e = handle_event();
            e.push_back(n >= 4 ? p[2] : 0x18);
            e.push_back(n >= 4 ? p[3] : 0xCC);
            event(kEventConnectionPacketTypeChanged, e);
            break;
        }
        case kHciAuthenticationRequested:
            command_status(opcode);
            event(kEventLinkKeyRequest, [&] {
                Bytes e;
                std::uint8_t a[6];
                remote_wire_address(a);
                append(e, a, 6);
                return e;
            }());
            break;
        case kHciSetConnectionEncryption: {
            command_status(opcode);
            Bytes e = handle_event();
            e.push_back(n >= 3 ? p[2] : 0);
            event(kEventEncryptionChange, e);
            break;
        }
        case kHciRemoteNameRequest: {
            command_status(opcode);
            Bytes e = address_event(0, true);
            Bytes name = name_field();
            e.insert(e.end(), name.begin(), name.end());
            event(kEventRemoteNameRequestComplete, e);
            break;
        }
        case kHciReadRemoteSupportedFeatures: {
            command_status(opcode);
            Bytes e = handle_event();
            const std::uint8_t features[8] = {0xBC, 0x02, 0x04, 0x38, 0x08, 0x00, 0x00, 0x00};
            append(e, features, 8);
            event(kEventReadRemoteSupportedFeaturesComplete, e);
            break;
        }
        case kHciReadRemoteVersionInformation: {
            command_status(opcode);
            Bytes e = handle_event();
            e.push_back(0x02);
            le16(e, 0x000F);
            le16(e, 0x0229);
            event(kEventReadRemoteVersionInformationComplete, e);
            break;
        }
        case kHciReadClockOffset: {
            command_status(opcode);
            Bytes e = handle_event();
            le16(e, 0x3818);
            event(kEventReadClockOffsetComplete, e);
            break;
        }
        case kHciSniffMode: {
            command_status(opcode);
            Bytes e = handle_event();
            e.push_back(2);
            le16(e, n >= 4 ? get_le16(p + 2) : 0x0008);
            event(kEventModeChange, e);
            break;
        }
        case kHciExitSniffMode: {
            command_status(opcode);
            Bytes e = handle_event();
            e.push_back(0);
            le16(e, 0);
            event(kEventModeChange, e);
            break;
        }
        case kHciWriteLinkPolicySettings:
        case kHciWriteAutomaticFlushTimeout:
        case kHciWriteLinkSupervisionTimeout: command_complete(opcode, handle_event()); break;
        case kHciInquiry:
            command_status(opcode);
            schedule_in(1000000000, [this] { event(kEventInquiryComplete, {0}); });
            break;
        case kHciReset:
        case kHciWritePinType:
        case kHciWriteLocalName:
        case kHciWritePageTimeout:
        case kHciWriteClassOfDevice:
        case kHciHostBufferSize:
        case kHciWriteInquiryScanType:
        case kHciWriteInquiryMode:
        case kHciWritePageScanType:
        case kHciVendorFc4c:
        case kHciVendorFc4f: command_complete(opcode, {0}); break;
        default:
            log("IOS: bluetooth HCI command %04x unknown\n", opcode);
            command_complete(opcode, {kHciUnknownCommandError});
            break;
        }
    }

    void request_connection() {
        if (connected_ || !page_scan_) {
            connecting_ = false;
            return;
        }
        Bytes e;
        std::uint8_t a[6];
        remote_wire_address(a);
        append(e, a, 6);
        const std::uint8_t remote_class[3] = {0x00, 0x04, 0x48};
        append(e, remote_class, 3);
        e.push_back(kLinkTypeAcl);
        event(kEventConnectionRequest, e);
    }

    void connection_complete() {
        connecting_ = false;
        connected_ = true;
        Bytes e = handle_event();
        std::uint8_t a[6];
        remote_wire_address(a);
        append(e, a, 6);
        e.push_back(kLinkTypeAcl);
        e.push_back(0);
        event(kEventConnectionComplete, e);
        // A Wii Remote reconnecting opens its HID channels itself.
        schedule_in(200000000, [this] {
            if (connected_ && !control_.connected && !control_.local) open_channel(control_, kPsmControl);
        });
    }

    void disconnect(std::uint8_t reason) {
        if (!connected_) return;
        connected_ = false;
        control_ = interrupt_ = sdp_ = {};
        stop_reports();
        Bytes e = handle_event();
        e.push_back(reason);
        event(kEventDisconnectionComplete, e);
    }

    void acl_out(const std::uint8_t* p, std::uint32_t n) {
        if (n < 4) return;
        const std::uint16_t header = get_le16(p), length = get_le16(p + 2);
        if (((header >> 12) & 3) == 1) log("IOS: bluetooth: fragmented ACL packet dropped\n");
        else if (n >= 8u && length >= 4) {
            const std::uint16_t l2_length = get_le16(p + 4), cid = get_le16(p + 6);
            const std::uint8_t* data = p + 8;
            const std::uint32_t size = std::min<std::uint32_t>(l2_length, n - 8);
            if (cid == kSignallingCid) signal(data, size);
            else if (cid == control_.local && control_.open()) hid_control(data, size);
            else if (cid == interrupt_.local && interrupt_.open()) hid_interrupt(data, size);
            else if (cid == sdp_.local) log("IOS: bluetooth: SDP request ignored\n");
        }
        Bytes e = {1};
        le16(e, kHandle);
        le16(e, 1);
        event(kEventNumberOfCompletedPackets, e);
    }

    void send_l2cap(std::uint16_t cid, const Bytes& payload) {
        Bytes b;
        le16(b, kHandle | 0x2000);
        le16(b, static_cast<std::uint16_t>(payload.size() + 4));
        le16(b, static_cast<std::uint16_t>(payload.size()));
        le16(b, cid);
        b.insert(b.end(), payload.begin(), payload.end());
        enqueue(acl_, std::move(b));
    }
    void send_signal(std::uint8_t code, std::uint8_t ident, const Bytes& data) {
        Bytes s = {code, ident};
        le16(s, static_cast<std::uint16_t>(data.size()));
        s.insert(s.end(), data.begin(), data.end());
        send_l2cap(kSignallingCid, s);
    }
    Channel* by_local(std::uint16_t cid) {
        for (Channel* c : {&control_, &interrupt_, &sdp_})
            if (c->local && c->local == cid) return c;
        return nullptr;
    }
    Channel* by_psm(std::uint16_t psm) {
        return psm == kPsmControl ? &control_ : psm == kPsmInterrupt ? &interrupt_ : psm == kPsmSdp ? &sdp_ : nullptr;
    }

    void open_channel(Channel& c, std::uint16_t psm) {
        c = {};
        c.psm = psm;
        c.local = next_cid_++;
        Bytes d;
        le16(d, psm);
        le16(d, c.local);
        send_signal(kL2capConnectionRequest, next_ident_++, d);
    }
    void configure(Channel& c) {
        Bytes d;
        le16(d, c.remote);
        le16(d, 0);
        const std::uint8_t mtu[4] = {0x01, 0x02, 0xB9, 0x00}; // MTU 185
        append(d, mtu, 4);
        send_signal(kL2capConfigurationRequest, next_ident_++, d);
    }
    void channel_progress() {
        if (control_.open() && !interrupt_.local) open_channel(interrupt_, kPsmInterrupt);
        if (control_.open() && interrupt_.open() && !reporting_) {
            last_buttons_ = 0xFFFF;
            reporting_ = true;
            schedule_tick();
        }
    }

    static std::uint16_t minimum_signal_size(std::uint8_t code) {
        switch (code) {
        case kL2capConnectionRequest:
        case kL2capDisconnectionRequest: return 4;
        case kL2capConnectionResponse:
        case kL2capConfigurationResponse: return 6;
        case kL2capConfigurationRequest: return 2;
        default: return 0;
        }
    }
    void signal(const std::uint8_t* p, std::uint32_t n) {
        while (n >= 4) {
            const std::uint8_t code = p[0], ident = p[1];
            if (config().trace_bluetooth) log("BT: L2CAP signal %02x\n", code);
            const std::uint16_t length = get_le16(p + 2);
            const std::uint8_t* d = p + 4;
            if (length > n - 4) break;
            if (length < minimum_signal_size(code)) {
                Bytes r;
                le16(r, kRejectNotUnderstood);
                send_signal(kL2capCommandReject, ident, r);
                p += 4 + length;
                n -= 4 + length;
                continue;
            }
            switch (code) {
            case kL2capConnectionRequest: {
                const std::uint16_t psm = get_le16(d), source = get_le16(d + 2);
                Channel* c = by_psm(psm);
                Bytes r;
                if (!c) {
                    le16(r, 0);
                    le16(r, source);
                    le16(r, kPsmNotSupported);
                    le16(r, 0);
                    send_signal(kL2capConnectionResponse, ident, r);
                    break;
                }
                *c = {};
                c->psm = psm;
                c->local = next_cid_++;
                c->remote = source;
                c->connected = true;
                le16(r, c->local);
                le16(r, source);
                le16(r, 0);
                le16(r, 0);
                send_signal(kL2capConnectionResponse, ident, r);
                configure(*c);
                break;
            }
            case kL2capConnectionResponse: {
                const std::uint16_t dest = get_le16(d), source = get_le16(d + 2), result = get_le16(d + 4);
                Channel* c = by_local(source);
                if (c && result == 0) {
                    c->remote = dest;
                    c->connected = true;
                    configure(*c);
                } else if (c && result != kConnectionPending) {
                    log("IOS: bluetooth: the stack refused channel %04x (result %u)\n", c->psm, result);
                }
                break;
            }
            case kL2capConfigurationRequest: {
                const std::uint16_t dest = get_le16(d);
                Channel* c = by_local(dest);
                Bytes r;
                le16(r, c ? c->remote : 0);
                le16(r, 0);
                le16(r, c ? 0 : 2);
                send_signal(kL2capConfigurationResponse, ident, r);
                if (c) {
                    c->they_configured = true;
                    channel_progress();
                }
                break;
            }
            case kL2capConfigurationResponse: {
                const std::uint16_t source = get_le16(d), result = get_le16(d + 4);
                if (Channel* c = by_local(source); c && result == 0) {
                    c->we_configured = true;
                    channel_progress();
                }
                break;
            }
            case kL2capDisconnectionRequest: {
                const std::uint16_t dest = get_le16(d), source = get_le16(d + 2);
                Bytes r;
                le16(r, dest);
                le16(r, source);
                send_signal(kL2capDisconnectionResponse, ident, r);
                if (Channel* c = by_local(dest)) *c = {};
                if (!interrupt_.open()) stop_reports();
                break;
            }
            case kL2capDisconnectionResponse:
            case kL2capCommandReject: break;
            default: {
                Bytes r;
                le16(r, kRejectNotUnderstood);
                send_signal(kL2capCommandReject, ident, r);
                break;
            }
            }
            p += 4 + length;
            n -= 4 + length;
        }
    }

    void hid_control(const std::uint8_t* p, std::uint32_t n) {
        if (!n) return;
        if ((p[0] & 0xF0) == kHidSetReport) {
            send_l2cap(control_.remote, {0x00});
            if (n > 1) output_report(p + 1, n - 1);
        }
    }
    void hid_interrupt(const std::uint8_t* p, std::uint32_t n) {
        if (n > 1 && p[0] == kHidOutput) output_report(p + 1, n - 1);
    }

    void input_report(const Bytes& r) {
        if (!interrupt_.open()) return;
        Bytes b = {kHidInput};
        b.insert(b.end(), r.begin(), r.end());
        send_l2cap(interrupt_.remote, b);
    }
    Bytes with_buttons(std::uint8_t id) {
        const std::uint16_t buttons = current_buttons();
        return {id, static_cast<std::uint8_t>(buttons >> 8), static_cast<std::uint8_t>(buttons)};
    }
    void ack(std::uint8_t report, std::uint8_t error = 0) {
        Bytes r = with_buttons(kInAcknowledge);
        r.push_back(report);
        r.push_back(error);
        input_report(r);
    }
    void status_report() {
        Bytes r = with_buttons(kInStatus);
        r.push_back(static_cast<std::uint8_t>((leds_ << 4) | (ir_ ? 0x08 : 0) | (speaker_ ? 0x04 : 0)));
        r.push_back(0);
        r.push_back(0);
        r.push_back(0xC0); // battery
        input_report(r);
    }

    void set_motor(bool on) {
        if (on == motor_) return;
        motor_ = on;
        host().motor(0, on);
    }

    void output_report(const std::uint8_t* p, std::uint32_t n) {
        const std::uint8_t id = p[0];
        const std::uint8_t* d = p + 1;
        if (config().trace_bluetooth) log("BT: output report %02x\n", id);
        const std::uint32_t size = n - 1;
        if (!size && id != kOutStatusRequest) return;
        const bool wants_ack = size && (d[0] & 0x02);
        if (size) set_motor(d[0] & 0x01);
        switch (id) {
        case kOutRumble: break;
        case kOutLeds:
            leds_ = d[0] >> 4;
            if (wants_ack) ack(id);
            break;
        case kOutReportMode:
            if (size >= 2) {
                continuous_ = d[0] & 0x04;
                mode_ = d[1];
                last_buttons_ = 0xFFFF;
            }
            if (wants_ack) ack(id);
            break;
        case kOutIrEnable:
        case kOutIrEnable2:
            ir_ = d[0] & 0x04;
            if (wants_ack) ack(id);
            break;
        case kOutSpeakerEnable:
            speaker_ = d[0] & 0x04;
            if (wants_ack) ack(id);
            break;
        case kOutSpeakerMute:
            if (wants_ack) ack(id);
            break;
        case kOutStatusRequest: status_report(); break;
        case kOutWriteMemory:
            if (size >= 21) write_memory(d);
            break;
        case kOutReadMemory:
            if (size >= 6) read_memory(d);
            break;
        case kOutSpeakerData: break;
        default: log("IOS: Wii Remote output report %02x\n", id); break;
        }
    }

    std::uint8_t* registers(std::uint32_t address) {
        switch (address >> 16) {
        case 0xA2: return &speaker_regs_[address & 0xFF];
        case 0xB0: return &ir_regs_[address & 0xFF];
        default: return nullptr;
        }
    }
    void write_memory(const std::uint8_t* d) {
        const bool regs = d[0] & 0x04;
        const std::uint32_t address = (d[1] << 16) | (d[2] << 8) | d[3];
        const std::uint32_t size = std::min<std::uint32_t>(d[4], 16);
        std::uint8_t error = 0;
        for (std::uint32_t i = 0; i < size; ++i) {
            if (regs) {
                if (std::uint8_t* r = registers(address + i)) *r = d[5 + i];
                else error = kNoSuchRegister;
            } else if (address + i < eeprom_.size()) {
                eeprom_[address + i] = d[5 + i];
            } else {
                error = kNoSuchAddress;
            }
        }
        ack(kOutWriteMemory, error);
    }
    void read_memory(const std::uint8_t* d) {
        const bool regs = d[0] & 0x04;
        const std::uint32_t address = (d[1] << 16) | (d[2] << 8) | d[3];
        std::uint32_t size = (d[4] << 8) | d[5];
        std::uint32_t offset = 0;
        do {
            const std::uint32_t chunk = std::min<std::uint32_t>(size - offset, 16);
            std::uint8_t error = 0, data[16] = {};
            for (std::uint32_t i = 0; i < chunk; ++i) {
                const std::uint32_t a = address + offset + i;
                if (regs) {
                    if (std::uint8_t* r = registers(a)) data[i] = *r;
                    else error = kNoSuchRegister;
                } else if (a < eeprom_.size()) {
                    data[i] = eeprom_[a];
                } else {
                    error = kNoSuchAddress;
                }
            }
            Bytes r = with_buttons(kInMemoryData);
            r.push_back(static_cast<std::uint8_t>(((chunk ? chunk - 1 : 0) << 4) | error));
            const std::uint32_t low = (address + offset) & 0xFFFF;
            r.push_back(static_cast<std::uint8_t>(low >> 8));
            r.push_back(static_cast<std::uint8_t>(low));
            append(r, data, 16);
            input_report(r);
            if (error) break;
            offset += chunk;
        } while (offset < size);
    }

    Remote remote() const { return host().remote(0); }
    std::uint16_t current_buttons() const {
        const Remote r = remote();
        return r.connected ? r.buttons : 0;
    }
    bool shaking() const {
        const Remote r = remote();
        return r.connected && r.shaking;
    }
    // Ten bits per axis; at rest the remote lies face up, with one g on Z.
    void acceleration(std::uint16_t a[3]) {
        a[0] = a[1] = 0x200;
        a[2] = 0x268;
        if (shaking()) {
            const bool phase = (shake_phase_++ / 3) & 1;
            a[0] = phase ? 0x3FF : 0x000;
            a[1] = phase ? 0x000 : 0x3FF;
            a[2] = phase ? 0x3FF : 0x100;
        } else {
            shake_phase_ = 0;
        }
    }

    void schedule_tick() {
        schedule_in(kReportNs, [this, run = report_run_] {
            if (run == report_run_) report_tick();
        });
    }
    void stop_reports() {
        reporting_ = false;
        ++report_run_;
        set_motor(false);
    }
    void report_tick() {
        schedule_tick();
        const std::uint16_t buttons = current_buttons();
        const bool moving = shaking() || shake_phase_;
        if (!continuous_ && buttons == last_buttons_ && !moving) return;
        last_buttons_ = buttons;
        data_report();
    }

    void data_report() {
        Bytes r = with_buttons(mode_);
        std::uint16_t a[3];
        acceleration(a);
        const bool accel = mode_ == kInButtonsAccel || mode_ == kInButtonsAccelIr12 || mode_ == kInButtonsAccelExt16 ||
                           mode_ == kInButtonsAccelIr10Ext6 || mode_ == kInInterleaved1 || mode_ == kInInterleaved2;
        if (accel) {
            r[1] |= static_cast<std::uint8_t>((a[0] & 3) << 5);
            r[2] |= static_cast<std::uint8_t>(((a[1] >> 1) & 1) << 5 | ((a[2] >> 1) & 1) << 6);
            r.push_back(static_cast<std::uint8_t>(a[0] >> 2));
            r.push_back(static_cast<std::uint8_t>(a[1] >> 2));
            r.push_back(static_cast<std::uint8_t>(a[2] >> 2));
        }
        std::size_t ir = 0, ext = 0;
        switch (mode_) {
        case kInButtons:
        case kInButtonsAccel: break;
        case kInButtonsExt8: ext = 8; break;
        case kInButtonsAccelIr12: ir = 12; break;
        case kInButtonsExt19: ext = 19; break;
        case kInButtonsAccelExt16: ext = 16; break;
        case kInButtonsIr10Ext9:
            ir = 10;
            ext = 9;
            break;
        case kInButtonsAccelIr10Ext6:
            ir = 10;
            ext = 6;
            break;
        case kInExt21:
            r.erase(r.begin() + 1, r.end());
            ext = 21;
            break;
        default:
            log("IOS: Wii Remote report mode %02x\n", mode_);
            mode_ = kInButtons;
            return;
        }
        r.insert(r.end(), ir, 0xFF); // no pointer
        r.insert(r.end(), ext, 0x00);
        input_report(r);
    }
};

Bluetooth bluetooth;

class BluetoothHandle final : public Handle {
public:
    Result ioctlv(const Request& r) override {
        switch (r.arg[0]) {
        case kControlTransfer: return bluetooth.control(r);
        case kBulkTransfer:
        case kInterruptTransfer: return bluetooth.transfer(r);
        default: log("IOS: bluetooth ioctlv %x\n", r.arg[0]); return done(kEInval);
        }
    }
    void close() override { bluetooth.close(); }
};

struct BluetoothService final : Service {
    std::unique_ptr<Handle> open(const std::string&, std::uint32_t, std::int32_t&) override {
        return std::make_unique<BluetoothHandle>();
    }
} bluetooth_service;

} // namespace

void add_bluetooth() {
    bluetooth = Bluetooth{};
    add_service("/dev/usb/oh1/57e/305", &bluetooth_service);
}

} // namespace starlet::ios
