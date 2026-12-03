// Mailbox protocol of the later JASystem DSP microcode, as The Wind Waker (GZLE01, IRAM hash
// 0xb7f560f5) and Pikmin 2 (GPVE01, 0x7d3da25c) upload it; the signal path is jaudio_dsp.cpp.
// Behaviour follows the uploaded words, checked against Dolphin's DSP LLE, and the games'
// CPU side (dspproc.c, dsptask.c, osdsp_task.c).
//
// DSP to CPU: as Sunshine's (jasystem.cpp): DCD10000 booted, DCD10004 sync, DCD10005 frame
// end raise the DSP interrupt; 0000 and 0004 are followed by an F355xxxx mail without one.
// CPU to DSP: a mail N > 0 is followed by N command words; a mail 0 by one release word,
// group in bits 16-19 and the group's 16-voice map below. A release lets the voice loop
// run up to the end of that group: the microcode renders voice v once a release of group
// v / 16 or later has come during the block.
// Commands, by bits 8-13 of the first word's high half: 1 setup, 2 render (sub-frames in
// the low byte of the high half, unsigned Q4.12 mixer level in the low half). Every other
// command, Dolby delay included (its words are not read again), is acknowledged with
// DCD10004 and F355 plus the command's high half.
// Render, per 80-sample block: prepare buses and effect lines, render the voices as
// releases allow, report DCD10004 / F355FF<block>, then mix and write the block. After the
// last block: DCD10005, then wait for the task action (CDD10003: continue).
//
// Everything runs on the thread that delivers the mails.
#include "jaudio.hpp"
#include "jaudio_dsp.hpp"

#include <chrono>
#include <cstdint>
#include <ctime>
#include <deque>
#include <utility>
#include <vector>

namespace starlet::dsp {
namespace {

class JasystemLater final : public Microcode {
public:
    JasystemLater(Host& host, JaudioDsp::Variant variant, const Options& options)
        : host_(host), verbosity_(options.verbosity), variant_(variant), dsp_(host, variant, options) {}
    const char* name() const override {
        return variant_ == JaudioDsp::Variant::WindWaker ? "JASystem (The Wind Waker)" : "JASystem (Pikmin 2)";
    }

    void start() override {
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
            const std::uint64_t cpu = verbosity_ >= 1 ? thread_cpu_ns() : 0;
            if (release_) {
                const std::uint16_t group = (value >> 16) & 0xF;
                dsp_.set_group_map(group, static_cast<std::uint16_t>(value));
                released_ = (group + 1u) * 16u;
            } else {
                commands_.push_back(std::move(words_));
            }
            words_.clear();
            run();
            if (verbosity_ >= 1) report_cost(thread_cpu_ns() - cpu);
            return;
        }
        if ((value >> 16) == 0xCDD1) {
            if (state_ != State::WaitTaskAction || (value & 0xFFFF) != 3) {
                if (reported_++ < 8) logf(host_, "DSP: JASystem task mail %08x not modelled", value);
                return;
            }
            state_ = State::Idle;
            run();
            return;
        }
        const std::uint16_t count = value & 0xFFFF;
        words_.clear();
        release_ = count == 0;
        left_ = count ? count : 1;
    }

private:
    enum class State { Idle, Voices, WaitTaskAction };

    void send_task(std::uint16_t low) { host_.send_mail(0xDCD10000u | low, true); }
    void send_audio(std::uint16_t low) { host_.send_mail(0xF3550000u | low, false); }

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
        case 1:
            dsp_.setup(extra, arg(1), arg(2), arg(3), arg(4));
            break;
        case 2:
            ++frames_;
            blocks_left_ = high & 0xFF;
            block_index_ = 0;
            dsp_.begin_frame(arg(1), arg(2), extra);
            begin_block();
            return;
        case 0: case 10: case 11: case 12: case 13: case 14: case 15:
            break;
        default:
            if (reported_++ < 8) logf(host_, "DSP: JASystem command %08x not modelled", w[0]);
            break;
        }
        send_task(4);
        send_audio(high);
    }

    void begin_block() {
        if (blocks_left_ == 0) {
            send_task(5);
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
        send_task(4);
        send_audio(static_cast<std::uint16_t>(0xFF00 | block_index_));
        --blocks_left_;
        dsp_.finish_block();
        begin_block();
    }

    static std::uint64_t thread_cpu_ns() {
        timespec t{};
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
        return std::uint64_t(t.tv_sec) * 1000000000ull + std::uint64_t(t.tv_nsec);
    }
    // Verbosity 1: the model's CPU time per audio frame, every 10 s.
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
    const JaudioDsp::Variant variant_;
    JaudioDsp dsp_;
    State state_ = State::Idle;
    std::deque<std::vector<std::uint32_t>> commands_;
    std::vector<std::uint32_t> words_;   // the unit being received
    std::uint32_t left_ = 0;
    bool release_ = false;
    std::uint32_t released_ = 0, voice_ = 0, blocks_left_ = 0, block_index_ = 0;
    std::uint64_t cost_ns_ = 0;
    std::chrono::steady_clock::time_point cost_since_;
    bool cost_started_ = false;
    std::uint32_t frames_ = 0;
    int reported_ = 0;
};

} // namespace

std::unique_ptr<Microcode> create_jasystem_later(Host& host, std::uint32_t hash, const Options& options) {
    const auto variant = hash == kPikmin2Hash ? JaudioDsp::Variant::Pikmin2 : JaudioDsp::Variant::WindWaker;
    return std::make_unique<JasystemLater>(host, variant, options);
}

} // namespace starlet::dsp
