// Signal path of the JAudio microcode family; jaudio_early.cpp, jasystem.cpp and jasystem_later.cpp
// drive it.
#pragma once

#include "starlet/dsp/microcode.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>

namespace starlet::dsp {

class JaudioDsp {
public:
    // Early is Luigi's Mansion's microcode, Jasystem Super Mario Sunshine's.
    enum class Variant { Early, AnimalCrossing, Jasystem, WindWaker, Pikmin2, TwilightPrincess, Galaxy };

    // The bus side of a block, recorded for synthesize() on another thread: buses, effect lines, mixing,
    // master level and output, and the resampling of voices without filters. The voice side runs at
    // once, so what the CPU reads back is ready with the block's mails.
    // The voice side owns data memory 0x000-0x37F, 0x3F8-0x8FF and 0xB00-0xBFF, the bus side the rest.
    // A voice or a frame whose addresses cross that line ends the recording (undefer).
    struct Synthesis {
        struct Mix {
            std::uint32_t samples;   // index of 80 samples in `samples`
            std::uint16_t bus;
            std::int16_t gain;
            std::int32_t delta;
        };
        struct Resample {
            std::uint32_t raw, out;   // indices in `samples`: a copy of the raw buffer, the output
            std::uint16_t phase, pitch;
        };
        bool frame = false, prepared = false, finished = false;
        std::uint16_t fx[0x40] = {};   // frame: effect parameters, outputs and level
        std::uint32_t left = 0, right = 0;
        std::int16_t level = 0;
        bool coefs_taken = false;
        std::int16_t coefs[0x100] = {};   // the resampling table, with the first Resample
        std::vector<Resample> resamples;
        std::vector<Mix> mixes;
        std::vector<std::int16_t> samples;
    };

    JaudioDsp(Host&, Variant, const Options&);
    void reset();
    // Main-memory addresses.
    void setup(std::uint16_t voices, std::uint32_t voice_table, std::uint32_t tables, std::uint32_t adpcm,
               std::uint32_t effects);
    // The level is Q4.12. With a job, recording starts here if the frame's effect lines allow the split.
    void begin_frame(std::uint32_t left, std::uint32_t right, std::uint16_t level, Synthesis* job = nullptr);
    // In this order for each 80-sample block; prepare_block runs before the CPU releases the voices.
    void prepare_block();
    void render_voices();
    void finish_block();
    // Jasystem: voice 0 in bit 63.
    void set_active_mask(std::uint32_t high, std::uint32_t low);
    // Later variants: the 16 voices from group * 16, the first in bit 15.
    void set_group_map(std::uint16_t group, std::uint16_t map);
    // Galaxy: the main-memory address that sample addresses are relative to.
    void set_sample_base(std::uint32_t address);
    // Twilight Princess and Galaxy: output addresses, zero for stereo.
    void set_four_channel(std::uint32_t front, std::uint32_t rear);
    // Renders nothing for a voice its group's map leaves out.
    void render_voice_at(std::uint32_t index);
    std::uint32_t voice_count() const { return voice_count_; }

    // The function waits until the other thread has run every job handed to it.
    void set_drain(std::function<void()>);
    // Records the next block. No effect while one is recorded or when the frame was not split.
    void defer(Synthesis*);
    // The job if its block has ended, and stops recording.
    Synthesis* take_finished();
    // Runs the recorded part here and stops recording.
    void undefer();
    // Any thread; one at a time, in order.
    void synthesize(Synthesis&);

private:
    using u8 = std::uint8_t;
    using u16 = std::uint16_t;
    using s16 = std::int16_t;
    using u32 = std::uint32_t;
    using s32 = std::int32_t;

    bool early() const { return variant_ == Variant::Early || variant_ == Variant::AnimalCrossing; }
    // 5-byte AFC and the AFC reader's done and end-of-sample checks.
    bool afc_checks() const { return variant_ != Variant::Early; }
    bool later() const {
        return variant_ == Variant::WindWaker || variant_ == Variant::Pikmin2 ||
               variant_ == Variant::TwilightPrincess || variant_ == Variant::Galaxy;
    }
    // Main-memory samples, no distortion filter.
    bool galaxy() const { return variant_ == Variant::Galaxy; }
    // Effect-line moves, the ring through scratch, the rear effect buses and four-channel output.
    bool galaxy_mix() const { return variant_ == Variant::TwilightPrincess || variant_ == Variant::Galaxy; }
    bool four_channel() const;
    s16 rs(u32 a) const { return static_cast<s16>(m_[a & 0xFFF]); }
    void ws(u32 a, s32 v) { m_[a & 0xFFF] = static_cast<u16>(v); }
    u32 r32(u32 a) const { return (u32(m_[a & 0xFFF]) << 16) | m_[(a + 1) & 0xFFF]; }
    void w32(u32 a, u32 v) {
        m_[a & 0xFFF] = static_cast<u16>(v >> 16);
        m_[(a + 1) & 0xFFF] = static_cast<u16>(v);
    }
    void dma_in(u32 mram, u32 dram, u32 words, DmaData data);
    void dma_out(u32 mram, u32 dram, u32 words, DmaData data);
    void copy_words(u32 from, u32 to, u32 count);
    void load(u16 src, int count, s16* out) const;
    // nullptr where the words wrap.
    u16* words(u16 at, int count) {
        at &= 0xFFF;
        return at + u32(count) <= 0x1000 ? &m_[at] : nullptr;
    }
    void report(const char* what, u32 value) const;
    u8 accel8();
    s16 accel16();

    void copy_scaled(u16 src, u16 dst, int count, s16 gain);
    void add_scaled(u16 src, u16 dst, int count, s16 gain);
    s16 mix_ramp(u16 src, u16 dst, s16 gain, s32 delta);
    s16 mix_samples(const s16* in, u16 dst, s16 gain, s32 delta);
    s16 mix(u16 src, u16 dst, s16 gain, s32 delta);
    u32 capture(u16 src);
    s16 record(u32 samples, u16 dst, s16 gain, s32 delta);
    void master_gain(u16 bus);
    void fir(u16 coefs, u16 data, int taps, bool scratch = true);
    void biquad(u16 coefs, u16 state, u16 data);

    void prepare_buses();
    void fold_rears();
    void finish_buses();
    bool separable_voice() const;
    bool separable_bus(u16 bus) const;

    void load_fx_line(int line);
    u32 fx_ring_address(int line);
    void prepare_effects();
    void finish_effects();
    void update_patterns();
    void init_modulated_delay();
    void modulated_delay();

    void render_voice(u32 address, bool whole = true);
    void zero_fill(int count);
    void copy_run(u32 from, int count);
    void decode_afc(u32 dst);
    void compute_afc_position();
    void decode_afc_buffered();
    void afc_silence();
    void afc_block_boundary();
    void copy_afc_retained(int& n, bool bounded);
    void afc_buffered(int n);
    void compute_afc_hq_position();
    void afc_aligned(int n);
    void decode_afc_blocks(u16 count);
    void copy_afc_buffered();
    void afc_later(u16 n);
    void compute_pcm_position(bool wide);
    void read_pcm(int count, bool wide);
    void read_pcm_main(int count, bool wide);
    void pcm_aram(int n, bool wide);
    void mram_samples(u16 count);
    void pcm_mram(int n);
    void generate(u16 type);
    u16 pattern(u16 table, u16 phase, u16 pitch, bool modulated);
    void resample();
    static s16 interpolate(const s16* coefs, const s16* raw, u16 phase, u16 pitch, int from, int to, s16* out);
    void end_resample(u16 phase, u16 pitch, s16 last);
    void resample_voice();
    bool writes_voice_out() const;
    void materialize();
    void filter_voice();
    void mix_sends();
    void mix_positional();

    Host& host_;
    Variant variant_;
    int verbosity_;
    bool skip_voices_, full_reads_;
    u16 m_[0x1000] = {};
    u32 voice_table_ = 0, fx_table_ = 0, out_left_ = 0, out_right_ = 0, voice_count_ = 0;
    s32 master_gain_ = 0;
    u32 accel_ = 0;
    const u8* aram_ = nullptr;
    // Galaxy: the main-memory bytes of the AFC blocks being decoded.
    const u8* window_ = nullptr;
    u32 window_start_ = 0, window_size_ = 0;
    u16 ar3_ = 0, filtered_ = 0;
    bool configured_ = false;
    mutable std::atomic<int> reports_{0};
    u16 logged_fx_[4][16] = {};
    Synthesis* job_ = nullptr;
    bool frame_split_ = true;
    // Where the job holds the output of a voice that resamples on the other thread. voice_prefix_ words
    // from before the output precede it.
    static constexpr u32 kNone = ~0u;
    u32 voice_out_ = kNone;
    u16 voice_prefix_ = 0;
    bool prefix_taken_ = false;
    // The output words in data memory are not written yet (materialize).
    bool pending_ = false;
    u16 pending_phase_ = 0, pending_pitch_ = 0;
    std::function<void()> drain_;
};

} // namespace starlet::dsp
