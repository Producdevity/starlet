// Mailbox protocol of the later JASystem microcode (The Wind Waker, Pikmin 2, Twilight Princess, Super
// Mario Galaxy), read from the uploaded words and the games' CPU side (dspproc.c, dsptask.c,
// osdsp_task.c).
//
// The mails are Sunshine's (jasystem.cpp), but a mail 0 is followed by one release word: a group in bits
// 16-19 and its 16-voice map. Voice v renders once a release of group v / 16 or later has come during
// the block.
#include "jaudio.hpp"
#include "jaudio_dsp.hpp"
#include "render_thread.hpp"

#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>

namespace starlet::dsp {
namespace {

constexpr std::uint32_t kCmdFourChannel = 13, kCmdSampleBase = 14;

class JasystemLater final : public Microcode {
public:
    JasystemLater(Host& host, JaudioDsp::Variant variant, const Options& options)
        : host_(host), verbosity_(options.verbosity), inline_(options.render_inline), variant_(variant),
          dsp_(host, variant, options) {}
    const char* name() const override {
        switch (variant_) {
        case JaudioDsp::Variant::WindWaker: return "JASystem (The Wind Waker)";
        case JaudioDsp::Variant::TwilightPrincess: return "JASystem (Twilight Princess)";
        case JaudioDsp::Variant::Galaxy: return "JASystem (Super Mario Galaxy)";
        default: return "JASystem (Pikmin 2)";
        }
    }

    void start() override {
        thread_.drain();
        voices_ = 0;
        dsp_.reset();
        commands_.clear();
        left_ = 0;
        released_ = 0;
        state_ = State::Idle;
        host_.send_mail(0xDCD10000u, true);
        host_.send_mail(0xF3551111u, false);
    }

    void mail(std::uint32_t value) override {
        if (left_) {
            words_.push_back(value);
            if (--left_) return;
            deliver({release_ ? Unit::Release : Unit::Command, std::move(words_)});
            words_.clear();
            return;
        }
        if ((value >> 16) == 0xCDD1) {
            deliver({Unit::Task, {value}});
            return;
        }
        const std::uint16_t count = value & 0xFFFF;
        words_.clear();
        release_ = count == 0;
        left_ = count ? count : 1;
    }

private:
    enum class State { Idle, Voices, WaitTaskAction };
    struct Unit {
        enum Kind { Command, Release, Task } kind;
        std::vector<std::uint32_t> words;
    };

    void deliver(Unit unit) {
        if (inline_) return apply(unit);
        const std::uint32_t first = unit.words[0];
        const bool acknowledged = unit.kind == Unit::Command && ((first >> 24) & 0x3F) != kJasystemRender;
        if (unit.kind == Unit::Command && ((first >> 24) & 0x3F) == kJasystemSetup) voices_ = first & 0xFFFF;
        // The block cannot end before its last release, and a wake costs the guest about 40 us on a
        // Cortex-A53, so earlier releases wake nobody.
        const bool wake = unit.kind != Unit::Release || (((first >> 16) & 0xF) + 1u) * 16u >= voices_;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            queue_.push_back(std::move(unit));
        }
        thread_.submit(wake);
        // The CPU spins on a flag that the acknowledgement's interrupt clears (dspproc.c), and the guest
        // takes interrupts only where its code calls in, as here.
        if (acknowledged) thread_.drain();
    }

    bool apply_next() {
        Unit unit;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            unit = std::move(queue_.front());
            queue_.pop_front();
        }
        apply(unit);
        return state_ != State::Voices;   // no block waits for a release
    }

    void apply(Unit& unit) {
        const std::uint64_t cpu = verbosity_ >= 1 ? thread_cpu_ns() : 0;
        if (unit.kind == Unit::Release) {
            const std::uint32_t value = unit.words[0];
            const std::uint16_t group = (value >> 16) & 0xF;
            dsp_.set_group_map(group, static_cast<std::uint16_t>(value));
            released_ = (group + 1u) * 16u;
        } else if (unit.kind == Unit::Command) {
            commands_.push_back(std::move(unit.words));
        } else {
            const std::uint32_t value = unit.words[0];
            if (state_ != State::WaitTaskAction || (value & 0xFFFF) != kActionContinue) {
                if (reported_++ < 8) logf(host_, "DSP: JASystem task mail %08x not modelled", value);
                return;
            }
            state_ = State::Idle;
        }
        run();
        if (verbosity_ >= 1 && unit.kind != Unit::Task) report_cost(thread_cpu_ns() - cpu);
    }

    bool galaxy() const { return variant_ == JaudioDsp::Variant::Galaxy; }
    bool four_channel() const { return galaxy() || variant_ == JaudioDsp::Variant::TwilightPrincess; }

    void run() {
        for (;;) {
            if (state_ == State::Idle) {
                if (commands_.empty()) return;
                std::vector<std::uint32_t> words = std::move(commands_.front());
                commands_.pop_front();
                execute(words);
            } else if (state_ == State::Voices) {
                const std::uint32_t count = dsp_.voice_count();
                while (voice_ < count && released_ > voice_) dsp_.render_voice_at(voice_++);
                if (voice_ < count) return;
                end_block();
            } else {
                return;
            }
        }
    }

    void execute(const std::vector<std::uint32_t>& w) {
        const std::uint16_t high = static_cast<std::uint16_t>(w[0] >> 16);
        const std::uint16_t extra = static_cast<std::uint16_t>(w[0]);
        auto arg = [&](std::size_t i) { return i < w.size() ? w[i] : 0u; };
        if (verbosity_ > 1) logf(host_, "DSP: JASystem command %08x (%zu words)", w[0], w.size());
        switch ((high >> 8) & 0x3F) {
        case kJasystemSetup:
            dsp_.setup(extra, arg(1), arg(2), arg(3), arg(4));
            break;
        case kJasystemRender:
            ++frames_;
            blocks_left_ = high & 0xFF;
            block_index_ = 0;
            if (four_channel()) {
                if (((arg(3) | arg(4)) & 0x7FFF0000u) && reported_++ < 8)
                    logf(host_, "DSP: JASystem four-channel output %08x %08x not modelled", arg(3), arg(4));
                dsp_.set_four_channel(arg(3), arg(4));
            }
            dsp_.begin_frame(arg(1), arg(2), extra);
            begin_block();
            return;
        case kCmdFourChannel:
            if (four_channel() && reported_++ < 8) logf(host_, "DSP: JASystem command %08x not modelled", w[0]);
            break;
        case kCmdSampleBase:
            if (galaxy()) dsp_.set_sample_base(arg(1));
            break;
        case 0: case 10: case 11: case 12: case 15:
            break;
        default:
            if (reported_++ < 8) logf(host_, "DSP: JASystem command %08x not modelled", w[0]);
            break;
        }
        send_task(host_, kTaskSync);
        send_audio(host_, high);
    }

    void begin_block() {
        if (blocks_left_ == 0) {
            send_task(host_, kTaskFrameEnd);
            state_ = State::WaitTaskAction;
            return;
        }
        dsp_.prepare_block();
        ++block_index_;
        voice_ = 0;
        state_ = State::Voices;
    }

    void end_block() {
        released_ = 0;
        send_task(host_, kTaskSync);
        send_audio(host_, static_cast<std::uint16_t>(0xFF00 | block_index_));
        --blocks_left_;
        dsp_.finish_block();
        begin_block();
    }

    void report_cost(std::uint64_t ns) {
        cost_ns_ += ns;
        const auto now = std::chrono::steady_clock::now();
        if (!cost_started_) cost_since_ = now, cost_started_ = true;
        if (now - cost_since_ < std::chrono::seconds(10)) return;
        if (frames_) logf(host_, "DSP: JASystem %.3f ms CPU per audio frame; %u frames in 10 s", cost_ns_ / 1e6 / frames_,
                          frames_);
        cost_ns_ = 0;
        frames_ = 0;
        cost_since_ = now;
    }

    Host& host_;
    const int verbosity_;
    const bool inline_;
    const JaudioDsp::Variant variant_;
    JaudioDsp dsp_;
    State state_ = State::Idle;
    std::deque<std::vector<std::uint32_t>> commands_;
    std::vector<std::uint32_t> words_;   // the unit being received
    std::uint32_t left_ = 0;
    bool release_ = false;
    std::uint32_t voices_ = 0;   // the voice count of the last setup, on the mail thread
    std::uint32_t released_ = 0, voice_ = 0, blocks_left_ = 0, block_index_ = 0;
    std::uint64_t cost_ns_ = 0;
    std::chrono::steady_clock::time_point cost_since_;
    bool cost_started_ = false;
    std::uint32_t frames_ = 0;
    int reported_ = 0;
    // From the mail thread to the render thread, under the mutex.
    std::deque<Unit> queue_;
    std::mutex mutex_;
    RenderThread thread_{[this] { return apply_next(); }, true};
};

} // namespace

std::unique_ptr<Microcode> create_jasystem_later(Host& host, std::uint32_t hash, const Options& options) {
    const auto variant = hash == kPikmin2Hash            ? JaudioDsp::Variant::Pikmin2
                         : hash == kTwilightPrincessHash ? JaudioDsp::Variant::TwilightPrincess
                         : hash == kGalaxyHash           ? JaudioDsp::Variant::Galaxy
                                                         : JaudioDsp::Variant::WindWaker;
    return std::make_unique<JasystemLater>(host, variant, options);
}

} // namespace starlet::dsp
