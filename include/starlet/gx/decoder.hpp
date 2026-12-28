#pragma once

#include "starlet/gx/state.hpp"

#include <array>
#include <bitset>
#include <string>
#include <vector>

namespace starlet::gx {

#if defined(STARLET_GX_TRACE)
namespace trace {
struct DecoderTap;
}
#endif

struct MemoryArrayView {
    ByteView bytes;
    // 0: canonical GX bytes. 2 or 4: native-endian words of that width.
    std::uint8_t native_unit = 0;
    // Each number is in host byte order at its own width. Overrides native_unit.
    bool host_order = false;
    // Advances when the CPU reports a write to the source. Zero when not tracked.
    std::uint64_t generation = 0;
};

class MemoryReader {
public:
    virtual ~MemoryReader() = default;
    // address names registered memory, never a native pointer. Writes canonical big-endian bytes. Must not call
    // back into the Decoder.
    virtual bool copy(std::uint32_t address, std::uint8_t* destination, std::size_t size) = 0;
    // For the matrices and lights of indexed XF loads, which a port may keep in host order.
    virtual bool copy_indexed_xf(std::uint8_t array, std::uint32_t address, std::uint8_t* destination,
                                 std::size_t size) {
        (void)array;
        return copy(address, destination, size);
    }
    // Optional. Valid until the next reader call or a write to the source.
    virtual ByteView view(std::uint32_t, std::size_t) { return {}; }
    // Optional: bytes from address to the end of its array, valid until the draw callback returns.
    virtual MemoryArrayView array_view(std::uint32_t) { return {}; }
    // For readers that track writes finer than whole arrays. An unchanged nonzero value promises unchanged bytes.
    virtual std::uint64_t range_generation(const MemoryArrayView& view, std::uint32_t address, std::size_t size) {
        (void)address;
        (void)size;
        return view.generation;
    }
    // Advances whenever an array_view or a generation could change; zero when unknown. While it stays the same,
    // the renderer skips checking generations.
    virtual std::uint64_t write_epoch() { return 0; }
    // Zero when unknown.
    virtual std::uint64_t source_generation(const void*) { return 0; }
    // Equal keys with equal nonzero generations promise equal bytes.
    struct SourceIdentity {
        const void* key = nullptr;
        std::uint64_t generation = 0;
    };
    virtual SourceIdentity source_identity(const void* bytes, std::size_t) { return {bytes, source_generation(bytes)}; }
    // Optional. Valid until the matching end_borrow. An empty result takes no borrow.
    virtual ByteView begin_borrow(std::uint32_t, std::size_t) { return {}; }
    virtual void end_borrow() {}
};

struct PrimitiveRun {
    std::uint8_t primitive = 0; // Opcode without its VAT bits.
    std::uint16_t vertex_count = 0;
    std::uint32_t offset = 0; // Of the first vertex within Draw::vertices.
};

struct Draw {
    std::uint8_t primitive = 0;
    std::uint8_t vat = 0;
    std::uint16_t vertex_count = 0;
    VertexLayout layout;
    ByteView vertices;
    // Set only under Limits::merge_primitives. vertices then spans every run, with a three-byte header before
    // each later one.
    const PrimitiveRun* runs = nullptr;
    std::uint16_t run_count = 0;
    bool merged() const { return run_count != 0; }
    std::uint32_t total_vertices() const;
};

class CommandSink {
public:
    virtual ~CommandSink() = default;
    // Views and references passed to the callbacks expire on return.
    virtual bool draw(const State& state, const Draw& command, MemoryReader& memory) = 0;
    virtual bool bp_write(const State& state, std::uint8_t address, std::uint32_t value) = 0;
    // Read once per decoder. False skips only bp_write.
    virtual bool observes_bp(std::uint8_t) const { return true; }
    virtual bool invalidate_vertices() = 0;
    // For opcodes in Limits::host_opcodes; input starts at the command. Sets consumed to the command's size. May
    // apply other commands with Decoder::inject. False rejects the stream.
    virtual bool host_command(const State&, ByteView, std::size_t&) { return false; }
    // For stream writes to Limits::filtered_bp. May change the value; false drops the write.
    virtual bool filter_bp(const State&, std::uint8_t, std::uint32_t&) { return true; }
};

enum class Error {
    none,
    invalid_input,
    unknown_opcode,
    unsupported_register,
    invalid_vertex_layout,
    truncated_command,
    invalid_xf_range,
    memory_read,
    display_list_depth,
    work_limit,
    command_size,
    sink_rejected,
    reentrant_call,
    processing_exception
};

struct Status {
    Error error = Error::none;
    std::string message;
    // After a failed display list: the offset in the fed bytes where the stream can go on, or 0.
    std::size_t resume = 0;
    explicit operator bool() const { return error == Error::none; }
};

struct Limits {
    std::size_t max_command_bytes = 16 * 1024 * 1024;
    std::size_t max_display_list_bytes = 16 * 1024 * 1024;
    std::size_t max_expanded_bytes = 64 * 1024 * 1024;
    std::size_t max_commands = 1024 * 1024;
    unsigned max_display_list_depth = 16;
    // Only for sinks that read Draw::runs.
    bool merge_primitives = false;
    // A Wii takes all 24 bits of the TLUT source in BP 0x64; a GameCube ignores the top three.
    bool wii = false;
    std::bitset<256> host_opcodes;
    std::bitset<256> filtered_bp;
    std::bitset<256> dropped_bp;
};

class Decoder {
public:
    Decoder(MemoryReader& memory, CommandSink& sink, Limits limits = {}, EfbLayout efb = {});
    const State& state() const { return state_; }
    const Status& status() const { return status_; }
    // general counts the commands that took the slow path, by opcode without a primitive's VAT bits.
    struct Counts {
        std::uint64_t fast_bp = 0, fast_cp = 0, fast_xf = 0, nops = 0, lists = 0, list_bytes = 0;
        std::array<std::uint64_t, 256> general{};
    };
    const Counts& counts() const { return counts_; }
    // Bytes may end anywhere. Errors latch until recover(); commands completed before them stay applied.
    Status feed(ByteView bytes);
    // Drops the unfinished command and keeps the registers. Does nothing inside the decoder's callbacks.
    void recover();
    // Appends bytes to a buffered command they cannot complete. False changes nothing; use feed.
    bool extend_pending(ByteView bytes);
    Status finish();
    // owned promises that bytes stay unchanged until this returns; otherwise they are copied.
    Status call_display_list(ByteView bytes, bool owned = false);
    Status write_u8(std::uint8_t value);
    Status write_u16(std::uint16_t value);
    Status write_u32(std::uint32_t value);
    Status write_f32(float value);
    // Whole hardware commands, between feeds or from host_command and filter_bp. They skip host_opcodes,
    // filtered_bp and dropped_bp; the contents of a display list they call do not.
    Status inject(ByteView bytes);
    // {} clears it. Counts as a BP change.
    void set_texture_extent(std::uint8_t map, TextureExtent extent);
    // The TLUT load of a BP 0x65 word, read from palette, because BP 0x64 reaches only 64 MiB on a GameCube.
    Status load_tlut(std::uint32_t control, ByteView palette);

private:
    friend struct TraceAccess;
    struct Budget {
        std::size_t commands = 0;
        std::size_t bytes = 0;
    };
    enum class Parse { complete, incomplete, failed };
    Parse command(ByteView input, std::size_t& consumed, unsigned depth, Budget& budget);
    // False leaves the input to command().
    bool bp_command(const std::uint8_t* input, std::size_t size, unsigned depth, Budget& budget, Parse& result);
    Parse host_command(ByteView input, std::size_t& consumed, unsigned depth, Budget& budget);
    bool stream_bp(std::uint32_t word);
    bool execute_list(std::uint32_t address, std::size_t size, unsigned depth, Budget& budget);
    bool charge_list(std::size_t size, unsigned depth, Budget& budget);
    bool parse_list(ByteView bytes, unsigned depth, Budget& budget);
    bool apply_bp(std::uint32_t word);
    // words are big-endian; the caller checks address + count against State::xf_words.
    void apply_xf(std::size_t address, const std::uint8_t* words, std::size_t count);
    bool load_palette(std::uint32_t control);
    bool read_memory(std::uint32_t address, std::uint8_t* destination, std::size_t size);
    bool fail(Error error, const char* message);
    void latch_exception() noexcept;
#if defined(STARLET_GX_TRACE)
    // Declared first: memory_ and sink_ bind to it.
    std::unique_ptr<trace::DecoderTap, void (*)(trace::DecoderTap*)> tap_;
#endif
    State state_;
    MemoryReader& memory_;
    CommandSink& sink_;
    Limits limits_;
    Status status_;
    struct CachedLayout {
        std::uint64_t revision = ~std::uint64_t{0};
        VertexLayout layout;
    };
    std::array<CachedLayout, 8> layouts_{};
    std::vector<PrimitiveRun> runs_;
    std::vector<std::uint8_t> pending_;
    std::size_t pending_required_ = 0; // Lower bound on the buffered command size.
    bool feeding_ = false;
    bool injecting_ = false;
    bool host_callback_ = false;
    const ByteView* palette_source_ = nullptr;
    enum class Fast { none, applied, failed };
    Fast fast_command(const std::uint8_t* p, std::size_t remaining, unsigned depth, Budget& budget,
                      std::size_t& consumed);
    bool fast_nop_ = false, fast_xf_ = false;
    enum class FastBp : std::uint8_t { none, plain, observed, dropped };
    std::array<FastBp, 256> fast_bp_{};
    std::bitset<256> plain_cp_, notify_bp_;
    Budget* budget_ = nullptr; // The running feed's budget, which injected commands share.
    Counts counts_;
};

} // namespace starlet::gx
