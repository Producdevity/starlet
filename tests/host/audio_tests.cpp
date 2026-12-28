#include "audio_ring.hpp"
#include "fake_audio.hpp"
#include "starlet/host/audio_output.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace starlet::host;
using fake::Clock;
using std::chrono::milliseconds;

namespace {

void require(bool value, const std::string& why) {
    if (!value) {
        std::fprintf(stderr, "audio: %s\n", why.c_str());
        std::exit(1);
    }
}

// Frame n holds n and its complement, so a lost, repeated or swapped frame shows.
void fill(std::vector<std::int16_t>& frames, std::size_t count, std::uint32_t first) {
    frames.resize(count * 2);
    for (std::size_t i = 0; i < count; ++i) {
        frames[i * 2] = std::int16_t(first + i);
        frames[i * 2 + 1] = std::int16_t(~(first + i));
    }
}
bool follows(const std::int16_t* frames, std::size_t count, std::uint32_t first) {
    for (std::size_t i = 0; i < count; ++i)
        if (frames[i * 2] != std::int16_t(first + i) || frames[i * 2 + 1] != std::int16_t(~(first + i))) return false;
    return true;
}

void ring_bounds() {
    AudioRing ring;
    ring.reset(100);
    std::vector<std::int16_t> in, out(400);
    fill(in, 60, 0);
    require(ring.write(in.data(), 60) && ring.level() == 60, "a write that fits");
    require(!ring.write(in.data(), 41) && ring.level() == 60, "a write past the capacity is refused whole");
    fill(in, 40, 60);
    require(ring.write(in.data(), 40) && ring.level() == 100, "the ring fills to its capacity, not its storage");
    require(ring.read(out.data(), 30) == 30 && follows(out.data(), 30, 0), "a partial read");
    require(ring.read(out.data(), 400) == 70 && follows(out.data(), 70, 30), "a read takes what is there");
    require(ring.read(out.data(), 10) == 0 && ring.level() == 0, "an empty read");
    require(ring.write(nullptr, 0) && ring.level() == 0, "an empty write");
}

// Odd sizes against a 128-frame store, across the counters' wrap.
void ring_wrap() {
    AudioRing ring;
    ring.reset(100, std::numeric_limits<std::size_t>::max() - 250);
    std::vector<std::int16_t> in, out(200);
    std::uint32_t written = 0, read = 0;
    for (unsigned round = 0; round < 400; ++round) {
        const std::size_t size = 1 + round * 37 % 61;
        fill(in, size, written);
        if (ring.write(in.data(), size)) written += std::uint32_t(size);
        const std::size_t got = ring.read(out.data(), 1 + round * 53 % 47);
        require(follows(out.data(), got, read),
                "frames keep their order and values across the store's end and the counters' wrap");
        read += std::uint32_t(got);
        require(ring.level() == written - read && ring.level() <= 100, "the level after the wrap");
    }
    require(read > 8000, "the test crossed the wrap");
}

void ring_threads() {
    AudioRing ring;
    ring.reset(1500);
    constexpr std::uint32_t total = 3000000;
    std::atomic<bool> failed{false}, refused{false};
    std::thread consumer([&] {
        while (!refused) std::this_thread::yield();
        std::mt19937 random(7);
        std::vector<std::int16_t> out(2048 * 2);
        std::uint32_t read = 0;
        while (read < total) {
            const std::size_t got = ring.read(out.data(), 1 + random() % 2048);
            if (!follows(out.data(), got, read)) failed = true;
            read += std::uint32_t(got);
            if (random() % 64 == 0) std::this_thread::yield();
        }
    });
    std::mt19937 random(11);
    std::vector<std::int16_t> in;
    std::uint32_t written = 0;
    while (written < total) {
        const std::size_t size = std::min<std::size_t>(1 + random() % 700, total - written);
        fill(in, size, written);
        if (ring.write(in.data(), size)) written += std::uint32_t(size);
        else refused = true;
    }
    consumer.join();
    require(!failed, "the consumer reads every frame once, in order");
}

void push(bool with_device) {
    fake::device.missing = !with_device;
    const std::size_t threads = with_device ? 0 : 1;
    AudioOutput output;
    constexpr unsigned rate = 48000;
    output.open_push(rate, 100);
    const AudioStats opened = output.stats();
    require(output.is_open() && output.sample_rate() == rate && opened.sample_rate == rate, "push opens at the rate");
    require(opened.device == with_device && output.device_error().empty() == with_device,
            with_device ? "the device opens: " + output.device_error() : "no device, and why");
    require(!with_device || opened.device_frames > 0, "the device buffer SDL granted");
    require(opened.ring_frames >= rate / 10, "the ring holds the 100 ms asked for");

    std::vector<std::int16_t> block;
    std::uint32_t written = 0;
    std::uint64_t kept = 0, refused = 0, refused_frames = 0;
    unsigned peak = 0;
    std::uint64_t nonzero = 0;
    const auto started = Clock::now();
    while (Clock::now() - started < milliseconds(800)) {
        fill(block, 240, written);
        if (output.write(block.data(), 240)) {
            for (std::int16_t sample : block) {
                peak = std::max(peak, unsigned(std::abs(int(sample))));
                nonzero += sample != 0;
            }
            kept += 240;
            written += 240;
        } else {
            ++refused;
            refused_frames += 240;
            fake::advance(milliseconds(2), threads);
        }
    }
    const AudioStats full = output.stats();
    require(full.frames == kept && full.dropped_writes == refused && full.dropped_frames == refused_frames,
            "kept and dropped writes are counted");
    require(full.peak == peak && full.nonzero_samples == nonzero, "peak and audible samples of the kept frames");
    require(full.underruns == 0, "no underrun while the producer keeps up: " + std::to_string(full.underruns));
    const double played = double(kept - output.queued()) / rate;
    require(std::abs(played - 0.8) < 0.012,
            "the device consumes at its rate: " + std::to_string(played) + " s in 0.8 s");

    fake::advance(milliseconds(300), threads);
    const AudioStats dry = output.stats();
    require(dry.underruns > 0 && dry.underrun_frames > 0, "an empty ring underruns");
    require(output.write(block.data(), 240), "writes resume after an underrun");
    fake::release([&] { output.close(); });
    require(!output.is_open() && !output.write(block.data(), 240), "no write after close");
}

struct PullCounter {
    std::atomic<std::uint64_t> frames{0}, pulls{0};
    std::atomic<bool> inside{false}, overlapped{false};
    std::atomic<std::size_t> size{0};
    std::atomic<unsigned> together{0}, most_together{0};
    Clock::time_point last{};
};

void pull_slices(void* context, std::int16_t* frames, std::size_t count) noexcept {
    auto& counter = *static_cast<PullCounter*>(context);
    if (counter.inside.exchange(true)) counter.overlapped = true;
    for (std::size_t i = 0; i < count * 2; ++i) frames[i] = std::int16_t(i % 7 ? 1000 : 0);
    counter.together = Clock::now() == counter.last ? counter.together + 1 : 1;
    counter.most_together = std::max(counter.most_together.load(), counter.together.load());
    counter.last = Clock::now();
    counter.size = count;
    counter.frames += count;
    ++counter.pulls;
    counter.inside = false;
}

void pull(bool with_device, unsigned pull_ms) {
    fake::device.missing = !with_device;
    const std::size_t threads = with_device ? 1 : 2;
    PullCounter counter;
    AudioOutput output;
    constexpr unsigned rate = 32028;
    output.open_pull(rate, pull_slices, &counter, pull_ms);
    require(output.stats().device == with_device, "pull opens with the expected device");
    fake::advance(milliseconds(0), threads); // The queued start.
    counter.most_together = 0;
    fake::advance(milliseconds(1000), threads);
    require(counter.most_together == 1, "one pull at a time");
    const AudioStats stats = output.stats();
    const std::uint64_t frames = counter.frames, pulls = counter.pulls;
    fake::release([&] { output.close(); });
    require(!output.is_open(), "close closes");
    require(!counter.overlapped, "pulls are serial");
    const std::size_t slice = rate / 200 * pull_ms / 5;
    require(counter.size == slice, "a pull is as long as asked for");
    require(stats.frames == frames, "pulled frames are counted");
    // One second at the rate plus the queued start: the device buffer and 15 ms more than a pull.
    const double seconds = double(frames - stats.device_frames - 3 * (rate / 200) - slice) / rate;
    require(std::abs(seconds - 1) < 0.02, "pulls follow the playback rate: " + std::to_string(seconds) + " s in 1 s");
    const std::uint64_t silent_per_slice = (slice * 2 + 6) / 7;
    require(stats.peak == 1000 && stats.nonzero_samples == pulls * (slice * 2 - silent_per_slice),
            "peak and audible samples of the pulled frames");
    require(stats.underruns == 0, "no underrun while pulls keep up: " + std::to_string(stats.underruns));
    require(stats.dropped_writes == 0, "the ring never refuses the feeder");
}

void rejects() {
    AudioOutput output;
    bool threw = false;
    try {
        output.open_push(100);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    require(threw && !output.is_open(), "a rate below 8 kHz is refused");
    threw = false;
    try {
        output.open_pull(48000, nullptr, nullptr);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    require(threw && !output.is_open(), "a pull without a function is refused");
    threw = false;
    try {
        output.open_pull(48000, pull_slices, nullptr, 12);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    require(threw && !output.is_open(), "a pull of 12 ms is refused");
    require(!output.write(nullptr, 0), "no write before open");
}

// Below the start level the device plays silence and takes nothing.
void push_level() {
    AudioOutput output;
    output.open_push(48000);
    std::vector<std::int16_t> block;
    fill(block, 240, 0);
    require(output.queued() == 0, "an empty queue");
    require(output.write(block.data(), 240) && output.write(block.data(), 240) && output.queued() == 480,
            "the frames written so far");
}

std::string temporary(const char* name) {
    const char* const directory = std::getenv("TMPDIR");
    return std::string(directory ? directory : "/tmp") + "/starlet-audio-" + name + "-" + std::to_string(getpid()) +
           ".wav";
}

void probe_dump() {
    const std::string path = temporary("probe");
    std::remove(path.c_str());
    setenv("STARLET_AUDIO_PROBE", path.c_str(), 1);
    constexpr unsigned rate = 32000;
    {
        AudioOutput output;
        output.open_push(rate, 500);
        std::vector<std::int16_t> block;
        std::uint32_t written = 0;
        const auto started = Clock::now();
        while (Clock::now() - started < milliseconds(1500)) {
            fill(block, 160, written);
            if (output.write(block.data(), 160)) written += 160;
            fake::advance(milliseconds(3), 1);
        }
        fake::advance(milliseconds(900), 1);
        fake::release([&] { output.close(); });
    }
    unsetenv("STARLET_AUDIO_PROBE");
    std::FILE* file = std::fopen(path.c_str(), "rb");
    require(file != nullptr, "the probe writes its file");
    std::vector<unsigned char> bytes(1 << 22);
    const std::size_t size = std::fread(bytes.data(), 1, bytes.size(), file);
    std::fclose(file);
    std::remove(path.c_str());
    require(size > 44 && std::memcmp(bytes.data(), "RIFF", 4) == 0 && std::memcmp(bytes.data() + 36, "data", 4) == 0,
            "a WAV header");
    std::uint32_t data = 0, sample_rate = 0;
    std::memcpy(&data, bytes.data() + 40, 4);
    std::memcpy(&sample_rate, bytes.data() + 24, 4);
    require(sample_rate == rate && data == size - 44 && data % 4 == 0, "the header matches the data written");
    std::vector<std::int16_t> frames(data / 2);
    std::memcpy(frames.data(), bytes.data() + 44, data);
    const std::size_t count = data / 4;
    std::size_t at = 0;
    while (at + 1 < count && !(frames[at * 2] == 0 && frames[at * 2 + 1] == -1 && frames[at * 2 + 2] == 1)) ++at;
    require(count > 2000 && at + 1 < count, "the dump holds the pushed frames");
    std::size_t run = 0;
    while (at + run < count && follows(frames.data() + (at + run) * 2, 1, std::uint32_t(run))) ++run;
    require(run >= 1000, "the pushed frames follow each other in the dump: " + std::to_string(run));
    std::size_t tail = at + run;
    require(count - tail > 1000, "an underrun follows the pushed frames in the dump");
    for (std::size_t i = tail; i < count; ++i)
        require(frames[i * 2] == 0 && frames[i * 2 + 1] == 0, "an underrun plays silence, not stale samples");
}

void probe_limit() {
    const std::string path = temporary("limit");
    std::remove(path.c_str());
    setenv("STARLET_AUDIO_PROBE", path.c_str(), 1);
    setenv("STARLET_AUDIO_PROBE_SECONDS", "1", 1);
    {
        AudioOutput output;
        output.open_push(32000, 500);
        std::vector<std::int16_t> block;
        std::uint32_t written = 0;
        const auto started = Clock::now();
        while (Clock::now() - started < milliseconds(1800)) {
            fill(block, 160, written);
            if (output.write(block.data(), 160)) written += 160;
            fake::advance(milliseconds(3), 1);
        }
        fake::release([&] { output.close(); });
    }
    unsetenv("STARLET_AUDIO_PROBE");
    unsetenv("STARLET_AUDIO_PROBE_SECONDS");
    std::FILE* file = std::fopen(path.c_str(), "rb");
    require(file != nullptr, "the limited probe writes its file");
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    std::fclose(file);
    std::remove(path.c_str());
    require(size == 44 + 32000 * 4, "the dump stops at its limit: " + std::to_string(size));
}

}

int main() {
    ring_bounds();
    ring_wrap();
    ring_threads();
    rejects();
    push_level();
    push(true);
    pull(true, 5);
    pull(true, 20);
    probe_dump();
    probe_limit();
    push(false);
    pull(false, 5);
    pull(false, 20);
    std::puts("audio: ring order and bounds, push and pull pacing with and without a device");
    return 0;
}
