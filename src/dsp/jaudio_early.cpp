// Mailbox protocol of the early JAudio microcode (Luigi's Mansion, Animal Crossing).
//
// A command is a header mail, with the command in bits 24-30, then its operands. The ack is
// 0x80000000 | the handler's address (0x62 + 2 * command), or the sub-frame count for a frame.
// Each mail after a frame's ack renders one 80-sample sub-frame and raises the interrupt without a
// mail. The microcode prepares a sub-frame, effect-ring reads included, before it waits for its mail.
#include "jaudio.hpp"
#include "jaudio_dsp.hpp"
#include "render_thread.hpp"

#include <cstdint>
#include <vector>

namespace starlet::dsp {
namespace {

constexpr std::uint32_t kCmdNop = 0x00, kCmdSetup = 0x01, kCmdFrame = 0x02, kCmdNoAck = 0x03, kCmdLoadTable = 0x0B;
constexpr std::uint32_t kCmdGbaKeyExchange = 0x0C;

class JaudioEarly final : public Microcode {
public:
    JaudioEarly(Host& host, bool crossing, const Options& options)
        : host_(host), inline_(options.render_inline), crossing_(crossing),
          dsp_(host, crossing ? JaudioDsp::Variant::AnimalCrossing : JaudioDsp::Variant::Early, options) {}
    const char* name() const override { return crossing_ ? "Jaudio (Animal Crossing)" : "Jaudio (early)"; }
    void start() override {
        thread_.drain();
        dsp_.reset();
        host_.send_mail(0x88881111u, false);
    }
    void mail(std::uint32_t value) override {
        thread_.drain();
        if (next_ < subframes_) {
            subframe();
            return;
        }
        if (words_.empty()) expected_ = length((value >> 24) & 0x7F, crossing_);
        words_.push_back(value);
        if (words_.size() < expected_) return;
        execute();
        words_.clear();
    }

private:
    static std::size_t length(std::uint32_t opcode, bool crossing) {
        switch (opcode) {
        case kCmdSetup: return 5;
        case kCmdFrame:
        case 0x04:
        case 0x05:
        case 0x06:
        case 0x07:
        case 0x08:
        case 0x09: return 3;
        case kCmdGbaKeyExchange: return crossing ? 2 : 3;
        case 0x0A: return crossing ? 1 : 2;
        case kCmdLoadTable: return 2;
        default: return 1;
        }
    }
    void execute() {
        const std::uint32_t command = (words_[0] >> 24) & 0x7F;
        switch (command) {
        case kCmdSetup: dsp_.setup(words_[0] & 0xFFFF, words_[1], words_[2], words_[3], words_[4]); break;
        case kCmdFrame:
            subframes_ = (words_[0] >> 16) & 0xFF;
            next_ = 0;
            dsp_.begin_frame(words_[1], words_[2], words_[0] & 0xFFFF);
            host_.send_mail(0x80000000u | subframes_, false);
            prepare_next();
            return;
        case kCmdNoAck: return;
        case kCmdNop:
        case kCmdLoadTable: break;
        case 0x0A:
        case 0x0D:
            if (crossing_) break;
            [[fallthrough]];
        default:
            if (!reported_) logf(host_, "DSP: Jaudio command %08x not modelled", words_[0]);
            reported_ = true;
            break;
        }
        host_.send_mail(0x80000062u + 2 * command, false);
    }
    void render() {
        dsp_.render_voices();
        dsp_.finish_block();
    }
    void prepare_next() {
        if (next_ < subframes_) dsp_.prepare_block();
    }
    void subframe() {
        ++next_;
        if (inline_) {
            render();
            host_.raise_interrupt();
            prepare_next();
            return;
        }
        thread_.submit();
    }
    Host& host_;
    const bool inline_, crossing_;
    JaudioDsp dsp_;
    std::vector<std::uint32_t> words_;
    std::size_t expected_ = 1;
    std::uint32_t subframes_ = 0, next_ = 0;
    bool reported_ = false;
    // Owns the voice and frame state while it has a job.
    RenderThread thread_{[this] {
        const bool frame_end = next_ >= subframes_;
        render();
        host_.post_interrupt();
        prepare_next();
        return frame_end;
    }};
};

} // namespace

std::unique_ptr<Microcode> create_jaudio_early(Host& host, std::uint32_t hash, const Options& options) {
    return std::make_unique<JaudioEarly>(host, hash == kAnimalCrossingHash, options);
}

} // namespace starlet::dsp
