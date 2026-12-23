#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace starlet::gx {

struct ByteView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

enum class AttributeMode : std::uint8_t { none, direct, index8, index16 };

struct Attribute {
    AttributeMode mode = AttributeMode::none;
    std::uint8_t components = 0;
    std::uint8_t format = 0;
    std::uint8_t fraction_bits = 0;
    std::uint8_t indices = 1;
    std::size_t fifo_bytes = 0;
};

struct VertexLayout {
    std::array<bool, 9> matrix_indices{};
    Attribute position;
    Attribute normal;
    std::array<Attribute, 2> colors{};
    std::array<Attribute, 8> texcoords{};
    bool byte_dequant = false;
    std::size_t stride = 0;
};

struct TexGen {
    bool projected = false;
    bool input_abc1 = false;
    std::uint8_t type = 0;
    std::uint8_t source_row = 0;
    std::uint8_t bump_source = 0;
    std::uint8_t bump_light = 0;
};

// A host texture's size past the 1024 texels an image register holds; zero when unset. It applies
// while the map's register holds the low ten bits of each dimension.
struct TextureExtent {
    std::uint16_t width = 0, height = 0;
    bool operator==(const TextureExtent& o) const { return width == o.width && height == o.height; }
    bool operator!=(const TextureExtent& o) const { return !(*this == o); }
};

struct PaletteBlock {
    std::array<std::uint8_t, 512> bytes{};
    std::uint64_t generation = 0;
    std::uint16_t valid_chunks = 0;
};

// The frame fills the EFB's top height rows, which depend on the game's render mode. Renderers keep the
// rows below, used for scratch work such as blur, in a separate target.
struct EfbLayout {
    static constexpr int width = 640, rows = 528;
    int height = 456;
    int strip_height() const { return rows - height; }
    bool valid() const { return height > 0 && height <= rows && height % 2 == 0; }
    bool operator==(const EfbLayout& other) const { return height == other.height; }
    bool operator!=(const EfbLayout& other) const { return !(*this == other); }
};

class State {
public:
    explicit State(EfbLayout efb = {});
    static constexpr std::size_t xf_words = 0x1058;
    static constexpr std::size_t palette_bytes = 512 * 1024;

    const EfbLayout& efb() const { return efb_; }
    std::uint32_t bp(std::uint8_t address) const { return bp_[address]; }
    std::uint32_t cp(std::uint8_t address) const { return cp_[address]; }
    // half: 0..7 for BP 0xE0..0xE7, whose bit 23 selects the konst bank.
    std::uint32_t tev_register(bool konst, std::uint8_t half) const;
    std::uint32_t xf(std::uint16_t address) const;
    const std::uint32_t* xf_data() const { return xf_.data(); } // xf_words entries.
    TexGen texgen(std::uint8_t index) const;
    // The current row. attribute: 0 position and normal, 1..8 texture coordinates.
    std::uint8_t matrix_index(std::uint8_t attribute) const;
    bool vertex_layout(std::uint8_t vat, VertexLayout& layout, std::string& error) const;
    // Offsets are relative to TMEM 0x80000.
    bool read_palette(std::size_t offset, std::uint8_t* destination, std::size_t size) const;
    bool palette_generation(std::size_t offset, std::size_t size, std::uint64_t& generation) const;
    std::uint64_t revision() const { return revision_; }
    // Change counters; each change also advances revision().
    std::uint64_t bp_revision() const { return bp_revision_; }
    // Leaves out the TEV colour registers.
    std::uint64_t bp_state_revision() const { return bp_state_revision_; }
    std::uint64_t cp_revision() const { return cp_revision_; }
    // Leaves out array bases and strides.
    std::uint64_t cp_layout_revision() const { return cp_layout_revision_; }
    std::uint64_t xf_memory_revision() const { return xf_memory_revision_; } // XF below 0x1000.
    std::uint64_t xf_register_revision() const { return xf_register_revision_; }
    // XF memory from 0x500: post-transform matrices and lights.
    std::uint64_t xf_post_light_revision() const { return xf_post_light_revision_; }
    std::uint64_t matrix_index_revision() const { return matrix_index_revision_; }
    // The words [first, end) whose write advanced xf_memory_revision() to revision.
    struct XfWrite { std::uint64_t revision = 0; std::uint16_t first = 0, end = 0; };
    XfWrite last_xf_memory_write() const { return last_xf_memory_write_; }
    const TextureExtent& texture_extent(std::uint8_t map) const { return texture_extents_[map & 7]; }
    // The register words of direct_program_words, in its order.
    const std::array<std::uint32_t, 96>& program_registers() const { sync_registers(); return program_registers_; }
    std::uint64_t program_register_hash() const { sync_registers(); return fold_lanes(program_lanes_.data()); }
    struct DrawRegisters {
        std::array<std::uint32_t, 278> words{};
        // Hash sums, four lanes each: words below 270, then the TEV colours.
        std::array<std::uint32_t, 8> lanes{};
        // batched leaves out the TEV colours, !indirect the indirect matrices.
        std::uint64_t hash(bool batched, bool indirect = true) const;
        bool matches(const DrawRegisters&, bool batched, bool indirect = true) const;
    };
    const DrawRegisters& draw_registers() const { sync_registers(); return draw_registers_; }

private:
    friend class Decoder;
    friend struct TraceAccess;
    // Writes only set a bit; the key words and hashes catch up when a draw reads them, because games
    // rewrite registers between draws.
    void mark_bp(std::uint8_t address) { bp_dirty_[address >> 6] |= std::uint64_t{1} << (address & 63); }
    void mark_xf(std::size_t address) {
        const std::size_t i = address - 0x1000;
        if (i < 88) xf_dirty_[i >> 6] |= std::uint64_t{1} << (i & 63);
    }
    void sync_registers() const {
        if (bp_dirty_[0] | bp_dirty_[1] | bp_dirty_[2] | bp_dirty_[3] | xf_dirty_[0] | xf_dirty_[1]) sync_dirty();
    }
    static std::uint64_t fold_lanes(const std::uint32_t* lanes) {
        auto h = (std::uint64_t{lanes[0]} | std::uint64_t{lanes[1]} << 32) ^
                 ((std::uint64_t{lanes[2]} | std::uint64_t{lanes[3]} << 32) * 0x9e3779b97f4a7c15ull);
        h = (h ^ (h >> 32)) * 0xd6e8feb86659fd93ull;
        return h ^ (h >> 29);
    }
    void sync_dirty() const;
    void program_bp(std::uint8_t address) const;
    void program_xf(std::uint16_t address) const;
    void program_word(unsigned index, std::uint32_t value) const;
    void draw_word(unsigned index, std::uint32_t value) const;
    void rebuild_registers() const;
    EfbLayout efb_;
    std::array<std::uint32_t, 256> bp_{};
    std::array<std::uint32_t, 256> cp_{};
    std::array<std::array<std::uint32_t, 8>, 2> tev_registers_{};
    std::array<std::uint32_t, xf_words> xf_{};
    std::array<std::shared_ptr<const PaletteBlock>, palette_bytes / 512> palette_{};
    std::array<std::uint8_t, 9> matrix_indices_{};
    std::uint32_t bp_mask_ = 0x00ffffff;
    std::uint64_t palette_generation_ = 0;
    std::uint64_t revision_ = 0;
    std::uint64_t bp_revision_ = 0, bp_state_revision_ = 0, cp_revision_ = 0, xf_memory_revision_ = 0, xf_register_revision_ = 0;
    std::uint64_t cp_layout_revision_ = 0, matrix_index_revision_ = 0, xf_post_light_revision_ = 0;
    XfWrite last_xf_memory_write_;
    std::array<TextureExtent, 8> texture_extents_{};
    mutable std::array<std::uint32_t, 96> program_registers_{};
    mutable std::array<std::uint32_t, 4> program_lanes_{};
    mutable DrawRegisters draw_registers_;
    mutable std::array<std::uint64_t, 4> bp_dirty_{};
    mutable std::array<std::uint64_t, 2> xf_dirty_{};
};

} // namespace starlet::gx
