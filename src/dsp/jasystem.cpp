// Mailbox protocol of Super Mario Sunshine's JASystem microcode, from doldecomp/sms
// (libs/JSystem/src/sms_jdsp.ds and its CPU side in dspproc.c, osdsp_task.c and dsptask.c).
//
// DSP to CPU: DCD1xxxx raises the interrupt (0000 booted, 0004 sync, 0005 frame end). F355xxxx follows
// 0000 and 0004 without one.
// CPU to DSP: a mail N > 0 is followed by N command words. A mail 0 is followed by the 64-voice mask in
// two words, which lets the next block's voices render. CDD1xxxx answers a frame end.
//
// A block is split between two threads (JaudioDsp::Synthesis). The voice side runs on the guest thread,
// as the CPU reads the voices back after the block's mails. The bus side runs on the DSP thread, one
// block behind or more: only the frame-end mail tells the CPU that outputs and effect rings are complete.
//
// Not modelled: commands 0x84-0x89 (their CPU wrappers are empty) and task switching (Sunshine adds no
// other DSP task).
#include "jaudio.hpp"
#include "jaudio_dsp.hpp"
#include "render_thread.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <utility>
#include <vector>

namespace starlet::dsp {
namespace {

class Jasystem final : public Microcode {
public:
    Jasystem(Host& host, const Options& options)
        : host_(host), verbosity_(options.verbosity), split_(!options.render_inline),
          dsp_(host, JaudioDsp::Variant::Jasystem, options) {
        dsp_.set_drain([this] { drain(); });
    }
    const char* name() const override { return "JASystem"; }

    void start() override {
        drain();
        dsp_.reset();
        gate_ = true;
        state_ = State::Idle;
        host_.send_mail(0xDCD10000u, true);
        host_.send_mail(0xF3551111u, false);
    }

    void mail(std::uint32_t value) override {
        if (left_) {
            words_.push_back(value);
            if (--left_ == 0) timed_apply(mask_ ? Unit::Mask : Unit::Command);
            return;
        }
        if ((value >> 16) == 0xCDD1) {
            words_.assign(1, value);
            timed_apply(Unit::Task);
            return;
        }
        const std::uint16_t count = value & 0xFFFF;
        words_.clear();
        mask_ = count == 0;
        left_ = count ? count : 2;
    }

private:
    enum class State { Idle, WaitGate, WaitTaskAction };
    enum class Unit { Mask, Command, Task };

    void timed_apply(Unit unit) {
        if (verbosity_ < 1) return apply(unit);
        const std::uint64_t cpu = thread_cpu_ns();
        apply(unit);
        report_cost(thread_cpu_ns() - cpu);
    }

    void apply(Unit unit) {
        switch (unit) {
        case Unit::Mask:
            // The DSP reads a mail with the mailbox's full flag in bit 31, so voices 0 and 32 are always
            // selected; their enable and done words decide.
            dsp_.set_active_mask(words_[0] | 0x80000000u, words_[1] | 0x80000000u);
            gate_ = false;
            break;
        case Unit::Command:
            commands_.push_back(words_);
            break;
        case Unit::Task:
            if (state_ != State::WaitTaskAction) {
                if (reported_++ < 8) logf(host_, "DSP: JASystem task mail %08x outside a frame end", words_[0]);
                return;
            }
            task_action(words_[0] & 0xFFFF);
            return;
        }
        run();
    }

    void task_action(std::uint16_t action) {
        if (action == kActionContinue) {
            state_ = State::Idle;
            run();
            return;
        }
        if (reported_++ < 8) logf(host_, "DSP: JASystem task action %u not modelled", action);
    }

    void run() {
        for (;;) {
            if (state_ == State::Idle) {
                if (commands_.empty()) return;
                std::vector<std::uint32_t> words = std::move(commands_.front());
                commands_.pop_front();
                execute(words);
            } else if (state_ == State::WaitGate) {
                if (gate_) return;
                block();
            } else {
                return;
            }
        }
    }

    void execute(const std::vector<std::uint32_t>& w) {
        drain();
        std::uint16_t high = static_cast<std::uint16_t>(w[0] >> 16);
        std::uint16_t extra = static_cast<std::uint16_t>(w[0]);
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
            dsp_.begin_frame(arg(1), arg(2), extra, split_ ? slot() : nullptr);
            begin_block();
            return;
        case 0: case 3: case 10: case 11: case 12: case 13: case 14: case 15:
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
            dsp_.undefer();
            drain();
            send_task(host_, kTaskFrameEnd);
            state_ = State::WaitTaskAction;
            return;
        }
        if (split_) dsp_.defer(slot());
        dsp_.prepare_block();
        state_ = State::WaitGate;
    }

    void block() {
        ++block_index_;
        dsp_.render_voices();
        gate_ = true;
        send_task(host_, kTaskSync);
        send_audio(host_, static_cast<std::uint16_t>(0xFF00 | block_index_));
        --blocks_left_;
        dsp_.finish_block();
        ++blocks_;
        if (dsp_.take_finished()) {
            ++split_blocks_;
            frame_end_[thread_.submitted() % kJobs] = blocks_left_ == 0;
            thread_.submit();
        }
        begin_block();
    }

    static constexpr std::uint32_t kJobs = 16;

    // Waits until a job is free.
    JaudioDsp::Synthesis* slot() {
        const std::uint32_t n = thread_.submitted();
        thread_.wait(n - kJobs + 1);
        return &jobs_[n % kJobs];
    }
    void drain() {
        const auto since = std::chrono::steady_clock::now();
        thread_.drain();
        if (verbosity_ >= 1) wait_ns_ += std::chrono::nanoseconds(std::chrono::steady_clock::now() - since).count();
    }
    bool synthesize() {
        const std::uint32_t n = next_job_++ % kJobs;
        const std::uint64_t cpu = verbosity_ >= 1 ? thread_cpu_ns() : 0;
        const bool frame_end = frame_end_[n];
        dsp_.synthesize(jobs_[n]);
        if (verbosity_ >= 1) worker_ns_.fetch_add(thread_cpu_ns() - cpu, std::memory_order_relaxed);
        return frame_end;
    }
    static std::uint64_t steady_ns() {
        return std::uint64_t(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
    }
    void report_cost(std::uint64_t ns) {
        cost_ns_ += ns;
        const std::uint64_t now = steady_ns();
        if (!cost_since_) cost_since_ = now;
        if (now - cost_since_ < 10000000000ull) return;
        if (frames_)
            logf(host_, "DSP: JASystem %.3f ms CPU per audio frame on the guest thread, %.3f ms on the DSP thread, "
                "%.3f ms waiting; %u frames, %u of %u blocks split in 10 s",
                cost_ns_ / 1e6 / frames_, worker_ns_.exchange(0) / 1e6 / frames_, wait_ns_ / 1e6 / frames_, frames_,
                split_blocks_, blocks_);
        cost_ns_ = 0;
        split_blocks_ = 0;
        blocks_ = 0;
        wait_ns_ = 0;
        frames_ = 0;
        cost_since_ = now;
    }

    Host& host_;
    const int verbosity_;
    const bool split_;
    JaudioDsp dsp_;
    JaudioDsp::Synthesis jobs_[kJobs];
    bool frame_end_[kJobs] = {};   // the job ends its frame
    std::uint32_t next_job_ = 0;   // render thread
    std::atomic<std::uint64_t> worker_ns_{0};
    std::uint64_t cost_ns_ = 0, cost_since_ = 0, wait_ns_ = 0;
    std::uint32_t frames_ = 0, blocks_ = 0, split_blocks_ = 0;
    State state_ = State::Idle;
    bool gate_ = true;
    std::deque<std::vector<std::uint32_t>> commands_;
    std::vector<std::uint32_t> words_;   // the unit being received
    std::uint32_t left_ = 0;
    bool mask_ = false;
    std::uint32_t blocks_left_ = 0, block_index_ = 0;
    int reported_ = 0;
    RenderThread thread_{[this] { return synthesize(); }};
};

} // namespace

std::unique_ptr<Microcode> create_jasystem(Host& host, const Options& options) {
    return std::make_unique<Jasystem>(host, options);
}

} // namespace starlet::dsp
