#include "starlet/gx/sync_stats.hpp"
#include "starlet/gx/gles/direct.hpp"
#include "starlet/gx/gles/program_builder.hpp"
#include "starlet/gx/vertex.hpp"
#include "culling.hpp"
#include "geometry_cache.hpp"
#include "gl_objects.hpp"
#include "gl_util.hpp"
#include "hash.hpp"
#include "line_point_setup.hpp"
#include "program_linker.hpp"
#include "program_table.hpp"
#include "recording_clock.hpp"
#include "resident_ranges.hpp"
#include "segment.hpp"
#include "segment_renderer.hpp"
#include "stream_cache.hpp"
#include "uniforms.hpp"
#include "vertex_arrays.hpp"

#include <tuple>
#include <algorithm>
#include <optional>
#include <array>
#include <atomic>
#include <cstddef>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <set>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <type_traits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace starlet::gx {
using namespace gl;
namespace {}
namespace {
std::size_t palette_bytes(TextureFormat format) {
    return format == TextureFormat::ci4      ? 32
           : format == TextureFormat::ci8    ? 512
           : format == TextureFormat::ci14x2 ? 32768
                                             : 0;
}
}

// Functions that call GL run on the GL thread, through run_gl or a segment's before and after; the others on the
// recording thread.
struct GlesDirect::Impl {
    struct TextureKey {
        std::uint32_t address = 0, image = 0, levels = 0, palette = 0;
        std::uint64_t palette_hash = 0;
        TextureCmprModel model = TextureCmprModel::reject_unverified;
        bool operator==(const TextureKey& o) const {
            return address == o.address && image == o.image && levels == o.levels && palette == o.palette &&
                   palette_hash == o.palette_hash && model == o.model;
        }
    };
    struct Texture {
        TextureKey key;
        std::uint64_t key_hash = 0, content = 0, validated = 0, used = 0, segment = 0;
        GLuint name = 0;
        std::size_t bytes = 0, source_bytes = 0;
        const std::uint8_t* pointer = nullptr;
        // Source write generation at the last content check.
        std::uint64_t generation = 0;
        bool volatile_data = false;
        // Source bytes as last decoded; see update_rows.
        std::vector<std::uint8_t> shadow;
    };
    std::uint64_t rendered_flushes = 0, strip_states = 0;
    std::vector<Program*> warming;
    bool first_covers = false; // Of the segment's first draw (covers_scissor).
    SegmentPool spare_segments;

    GlesDirectLimits limits;
    FramebufferFetch fetch;
    Target target;
    gl::RenderPass own_pass;
    gl::RenderPass& pass = target.pass ? *target.pass : own_pass;
    GlesDirectStats stats;
    RecordingClock clock;
    VertexArrays vertex_arrays;
    SegmentObjects objects{[this](auto op, bool wait) { run_gl(std::move(op), wait); },
                           [this](GLuint texture) { settle_copy(texture); }, vertex_arrays};
    UnreportedWrites unreported;
    ArrayViews array_views;
    GeometryCache geometries{limits, clock, stats, unreported, objects, array_views};
    StreamCache streams{limits, clock, stats, unreported, objects};
    ProgramTable programs{limits, fetch, clock, stats, [this](auto program) { evicted(std::move(program)); }};
    std::optional<ProgramLinker> linker;
    std::optional<SegmentRenderer> renderer;
    std::vector<std::unique_ptr<Texture>> textures;
    std::unordered_multimap<std::uint64_t, Texture*> texture_index;
    std::vector<std::pair<std::uint32_t, GLuint>> samplers;
    std::map<std::uint32_t, GlesResidentCopy> copies;
    // Copies that newer ones partly overlap, oldest first. No two copies own the same byte.
    std::vector<GlesResidentCopy> shadowed;
    static constexpr std::size_t max_shadowed = 8;
    std::uint64_t stamps = 0, serials = 0;
    // The most bytes a copy spans, so only copies starting this close before an address can reach it.
    std::size_t widest = 0;
    ResidentRanges published;
    // Reused once the GPU has retired their last frame: the driver waits before rendering into a texture in use.
    struct SpareTarget {
        int width, height;
        GLuint texture, framebuffer;
        std::uint64_t frame;
    };
    std::vector<SpareTarget> spare_targets;
    std::size_t spare_bytes = 0;
    // Textures made from a resident copy for lookups it cannot serve itself: its top-left part, its rows with memory
    // rows below, its values through a CI palette (key: the palette's hash), or memory with copies over it (key: the
    // sources).
    enum class CropKind : std::uint8_t { crop, extend, palette, compose };
    struct Crop {
        std::uint32_t token;
        unsigned width, height;
        GLuint texture, framebuffer;
        std::uint64_t key = 0;
        CropKind kind = CropKind::crop;
        GLuint palette = 0;
        std::uint64_t used = 0; // The last frame a lookup used a compose texture.
    };
    // The current lookup's sources; see composable().
    struct Placed {
        std::uint64_t serial;
        GLuint texture;
        int left, top, width, height;
    };
    std::vector<Placed> composing;
    std::vector<Crop> crops;
    std::vector<std::uint8_t> vertices, scratch;
    UniformBytes uniforms;
    // Bytes the bound GXMatrices ranges reach. Blocks are bound at their declared size, so flush pads uniforms to this.
    std::size_t uniform_reach = 0;
    std::array<TransformVector, transform_matrix_rows> draw_rows{};
    unsigned draw_row_count = 0;
    // GXTransform and GXPost as last appended, and as being built from them, so lanes a program does not read never
    // differ. Each builder leaves both equal.
    TransformUniforms shared_block{}, built_block{};
    struct {
        bool valid = false;
        std::uint64_t segment = 0;
        unsigned count = 0;
        std::uint32_t offset = 0;
    } last_matrices;
    struct {
        bool valid = false;
        std::uint64_t segment = 0, registers = 0, lights = 0, latch = 0;
        const Program* program = nullptr;
        std::uint32_t offset = 0;
    } last_shared;
    struct {
        bool valid = false;
        std::uint64_t segment = 0, lights = 0, rows = 0;
        std::uint32_t offset = 0;
    } last_post;
    std::vector<std::uint32_t> indices;
    std::vector<DrawRecord> records;
    std::vector<DrawStateRecord> states;
    std::vector<DirectRasterState> raster_states;
    // Recorded draws may still point at these plans.
    std::vector<std::shared_ptr<const void>> retired_plans;
    template <class T> void replace_plan(std::shared_ptr<const T>& plan, std::shared_ptr<const T> next) {
        if (plan) retired_plans.push_back(std::move(plan));
        plan = std::move(next);
    }
    DrawStateView state_view(std::uint32_t index) const {
        const auto& entry = states[index];
        return {raster_states[entry.raster], *entry.textures, entry.tev};
    }
    struct SnapshotSlot {
        std::uint64_t segment = 0, group = 0;
        std::uint32_t index = 0;
        bool expanded = false;
    };
    std::array<SnapshotSlot, 512> raster_snapshots;
    std::uint32_t snapshot_raster(std::uint64_t id, const DirectRasterState& value, bool expanded) {
        auto& slot = raster_snapshots[(id ^ (expanded ? (std::uint64_t{1} << 63) : 0)) % raster_snapshots.size()];
        if (slot.segment == clock.segment && slot.group == id && slot.expanded == expanded) return slot.index;
        const auto index = static_cast<std::uint32_t>(raster_states.size());
        raster_states.push_back(value);
        if (expanded) raster_states.back().raster.cull = 0;
        ++stats.raster_snapshots;
        stats.state_snapshot_bytes += sizeof(DirectRasterState);
        slot = {clock.segment, id, index, expanded};
        return index;
    }
    std::uint64_t next_state_group = 1;
    std::vector<VertexRun> runs;
    template <class Result, std::size_t N> struct GroupPlan {
        std::uint64_t hash = 0, id = 0;
        TextureCmprModel cmpr{};
        std::array<std::uint32_t, N> words{};
        std::shared_ptr<const Result> result;
    };
    std::array<GroupPlan<DirectRasterState, 32>, 256> raster_plans;
    std::array<GroupPlan<DirectTextureState, 160>, 1024> texture_plans;
    template <class Result, std::size_t N, std::size_t Entries, class Build>
    DrawStatus group_plan(std::array<GroupPlan<Result, N>, Entries>& cache, TextureCmprModel cmpr,
                          const std::array<std::uint32_t, N>& words, std::shared_ptr<const Result>& out, Build build,
                          std::uint64_t& hits, std::uint64_t& id) {
        std::uint64_t hash = 0;
        for (auto word : words) hash = (hash ^ word) * 0x100000001b3ull;
        auto& entry = cache[hash % cache.size()];
        if (entry.result && entry.hash == hash && entry.cmpr == cmpr && entry.words == words) {
            replace_plan(out, entry.result);
            id = entry.id;
            ++hits;
            return {};
        }
        const auto result = std::make_shared<Result>();
        const auto status = build(*result);
        if (status) {
            entry.hash = hash;
            entry.cmpr = cmpr;
            entry.words = words;
            replace_plan<Result>(entry.result, result);
            replace_plan<Result>(out, result);
            id = entry.id = next_state_group++;
        }
        return status;
    }
    struct StatePlan {
        const Program* program = nullptr;
        std::uint64_t hash = 0, segment = 0, used = 0;
        TextureCmprModel cmpr{};
        State::DrawRegisters registers;
        std::shared_ptr<const DirectRasterState> raster;
        std::shared_ptr<const DirectTextureState> textures;
        TevUniforms tev;
        StateGroups groups;
        std::uint32_t index = 0;
        bool expanded = false;
    };
    std::array<std::array<StatePlan, 2>, 2048> state_plans;
    DrawStatus grouped_state(const State& state, const Program& program, TextureCmprModel cmpr, StatePlan& out) {
        std::array<std::uint32_t, 32> raster{};
        unsigned n = 0;
        for (unsigned i = 0; i < 6; ++i) raster[n++] = state.xf(0x101a + i);
        for (auto address : {0, 0x20, 0x21, 0x22, 0x40, 0x41, 0x42, 0x43, 0x44, 0x59, 0x68})
            raster[n++] = state.bp(address) & (address == 0      ? 0x8c300u
                                               : address == 0x22 ? 1u << 22
                                               : address == 0x44 ? 3u
                                               : address == 0x68 ? 1u
                                                                 : 0xffffffu);
        for (unsigned i = 0xe8; i <= 0xf2; ++i) raster[n++] = state.bp(i);
        raster[n++] = state.bp(0xf4);
        raster[n++] = state.bp(0xf5);
        raster[n++] = state.efb().height;
        raster[n++] = program.plan->fast | (program.plan->rgba6 << 1) | (program.plan->early_depth << 2) |
                      (program.plan->needs_fetch << 3) | (program.plan->fog << 4);
        auto status = group_plan(
            raster_plans, TextureCmprModel{}, raster, out.raster,
            [&](auto& result) {
                return plan_direct_raster(state, *program.plan, result, limits.guard_band, limits.fractional_viewport);
            },
            stats.raster_plan_hits, out.groups.raster);
        if (!status) return status;
        std::array<std::uint32_t, 160> textures{};
        n = 0;
        const auto& plan = *program.plan;
        textures[n++] = plan.fast | (std::uint32_t{plan.maps} << 1) | (std::uint32_t{plan.tev.stage_count} << 9) |
                        (std::uint32_t{plan.indirect.lookup_mask} << 14);
        unsigned coordinates = 0;
        for (unsigned i = 0; i < 16; ++i) {
            const bool sampled = i < plan.tev.stage_count && tev_stage_samples(plan.tev, i);
            const auto& stage = plan.tev.stages[i];
            textures[n++] = sampled ? 1u | (stage.texture_map << 1) | (stage.texture_coord << 4) : 0;
            if (sampled) coordinates |= 1u << stage.texture_coord;
        }
        for (unsigned i = 0; i < 4; ++i) {
            const auto& lookup = plan.indirect.lookups[i];
            const bool active = plan.indirect.lookup_mask & (1u << i);
            textures[n++] = active ? 1u | (lookup.map << 1) | (lookup.coordinate << 4) : 0;
            if (active) coordinates |= 1u << lookup.coordinate;
        }
        if (plan.indirect.lookup_mask) {
            textures[n++] = state.bp(0) & 0x70000;
            for (unsigned i = 6; i < 0xf; ++i) textures[n++] = state.bp(i);
            for (unsigned i = 0; i < 16; ++i) textures[n++] = i < plan.tev.stage_count ? state.bp(0x10 + i) : 0;
            for (unsigned i = 0x25; i <= 0x27; ++i) textures[n++] = state.bp(i);
        } else n += 29;
        for (unsigned i = 0x30; i < 0x40; ++i) textures[n++] = coordinates & (1u << ((i - 0x30) / 2)) ? state.bp(i) : 0;
        for (unsigned i = 0x80; i < 0xc0; ++i) {
            const auto map = (i & 3) + (i >= 0xa0 ? 4 : 0);
            textures[n++] = (plan.maps & (1u << map)) && (i & 0x1f) < 0x1c ? state.bp(i) : 0;
        }
        for (unsigned i = 0; i < 8; ++i) {
            const auto extent = state.texture_extent(i);
            textures[n++] = plan.maps & (1u << i) ? extent.width | (std::uint32_t{extent.height} << 16) : 0;
        }
        out.tev = capture_tev_uniforms(state);
        out.groups.tev = next_state_group++;
        return group_plan(
            texture_plans, cmpr, textures, out.textures,
            [&](auto& result) { return plan_direct_textures(state, *program.plan, cmpr, result); },
            stats.texture_plan_hits, out.groups.textures);
    }
    DrawStatus plan_state(const State& state, const Program& program, TextureCmprModel cmpr, std::uint32_t& index,
                          bool expanded = false) {
        const auto& registers = state.draw_registers();
        const bool indirect = program.plan->indirect.lookup_mask;
        const auto hash = registers.hash(true, indirect);
        auto& ways = state_plans[(hash ^ (reinterpret_cast<std::uintptr_t>(&program) >> 4)) % state_plans.size()];
        const auto holds = [&](const StatePlan& s) {
            return s.program == &program && s.hash == hash && s.cmpr == cmpr;
        };
        auto& cached = ways[holds(ways[0]) ? 0 : holds(ways[1]) ? 1 : ways[0].used > ways[1].used];
        cached.used = ++sequence;
        if (holds(cached) && registers.matches(cached.registers, true, indirect)) {
            ++stats.state_hits;
            const bool same_regular =
                !std::memcmp(registers.words.data() + 270, cached.registers.words.data() + 270, 32);
            if (cached.segment == clock.segment && cached.expanded == expanded &&
                (program.plan->batched || same_regular)) {
                index = cached.index;
                ++stats.state_reuses;
                return {};
            }
            if (!program.plan->batched && !same_regular) {
                cached.tev = capture_tev_uniforms(state);
                cached.groups.tev = next_state_group++;
            }
            if (!same_regular) {
                std::copy_n(registers.words.data() + 270, 8, cached.registers.words.data() + 270);
                std::copy_n(registers.lanes.data() + 4, 4, cached.registers.lanes.data() + 4);
            }
        } else {
            ++stats.state_misses;
            cached.program = nullptr;
            const auto status = grouped_state(state, program, cmpr, cached);
            if (!status) return status;
            cached.program = &program;
            cached.hash = hash;
            cached.cmpr = cmpr;
            cached.registers = registers;
        }
        index = static_cast<std::uint32_t>(states.size());
        const auto raster = snapshot_raster(cached.groups.raster, *cached.raster, expanded);
        states.push_back({raster, cached.textures.get(), cached.tev, cached.groups, expanded});
        strip_states += cached.raster->raster.strip || cached.raster->raster.split;
        stats.state_snapshot_bytes += sizeof(DrawStateRecord);
        ++stats.state_plans;
        cached.segment = clock.segment;
        cached.index = index;
        cached.expanded = expanded;
        return {};
    }
    std::uint64_t sequence = 0;
    // The last frame that used every texture.
    std::uint64_t textures_in_use = 0;
    struct {
        std::uint64_t bp = 0;
        const Program* program = nullptr;
        bool rejects = false;
    } last_alpha;
    struct {
        bool valid = false;
        std::uint64_t bp = 0, xf = 0, segment = 0;
        const Program* program = nullptr;
        std::uint32_t index = 0;
        TextureCmprModel cmpr{};
    } last_state;
    struct {
        bool valid = false;
        std::uint64_t memory = 0, registers = 0, indices = 0, segment = 0, latch = 0;
        const Program* program = nullptr;
        bool full = false;
        UniformBlocks blocks;
        std::array<std::uint32_t, 3> latches{};
    } last_uniform;
    // The normal, binormal and tangent the XF latched; latch_components is 0, 3 or 9.
    std::uint8_t latch_components = 0;
    std::array<float, 9> latch{};
    std::uint64_t latch_revision = 0;
    // Decoded only when a draw reads the latch.
    LatchedNormal pending_latch;
    bool latch_pending = false;
    void resolve_latch() {
        if (!latch_pending) return;
        latch_pending = false;
        auto vectors = latch;
        decode_normal(pending_latch, vectors);
        if (vectors != latch) {
            latch = vectors;
            ++latch_revision;
        }
    }
    struct {
        bool valid = false;
        std::uint64_t bp = 0, segment = 0, frame = 0;
        const Program* program = nullptr;
        std::array<GLuint, 8> textures{}, samplers{};
        std::array<std::uint64_t, 8> palettes{};
    } last_textures;
    static std::uint64_t palette_generation(const State& state, const TextureDescriptor& d) {
        const auto bytes = palette_bytes(d.format);
        std::uint64_t generation = 0;
        if (bytes && !state.palette_generation(d.palette_offset, bytes, generation)) return ~std::uint64_t{0};
        return generation;
    }
    bool same_palettes(const State& state, const Program& p) const {
        const auto planned = state_view(last_state.index);
        for (unsigned map = 0; map < 8; ++map)
            if (p.plan->maps & (1u << map))
                if (palette_generation(state, planned.textures[map]) != last_textures.palettes[map]) return false;
        return true;
    }
    struct {
        bool valid = false;
        std::uint64_t segment = 0, frame = 0;
        const Program* program = nullptr;
        std::uint32_t state = 0;
        std::array<GLuint, 8> textures{}, samplers{};
        bool expanded = false;
        std::uint32_t options = 0;
    } batch;
    std::uint32_t append_block(const void* data, std::size_t bytes, std::size_t declared) {
        const auto offset = (uniforms.size() + uniform_alignment - 1) / uniform_alignment * uniform_alignment;
        uniforms.resize(offset + bytes);
        std::memcpy(uniforms.data() + offset, data, bytes);
        uniform_reach = std::max(uniform_reach, offset + declared);
        return static_cast<std::uint32_t>(offset);
    }
    // Position (unless the CPU transforms the batch), normal when read, then each texgen's rows. latches name the rows.
    void pack_matrix_rows(const State& state, const TransformPipeline& t, bool batched,
                          std::array<std::uint32_t, 3>& latches) {
        const auto* xf = state.xf_data();
        unsigned n = 0;
        latches = {};
        if (!batched) {
            const unsigned pn = state.matrix_index(0);
            std::memcpy(draw_rows[0].data(), xf + pn * 4, 48);
            n = 3;
            if (transform_reads_normal_matrix(t)) {
                latches[0] = 3u << 24;
                for (unsigned k = 0; k < 3; ++k, ++n) {
                    std::memcpy(draw_rows[n].data(), xf + 0x400 + (pn % 32 + k) * 3, 12);
                    draw_rows[n][3] = 0.0f;
                }
            }
        }
        std::array<std::uint8_t, 8> base{}, rows{};
        for (unsigned i = 0; i < t.texgen_count; ++i) {
            if (t.texgens[i].type != 0) continue;
            const unsigned row = state.matrix_index(static_cast<std::uint8_t>(1 + i)),
                           count = t.texgens[i].projected ? 3 : 2;
            rows[i] = static_cast<std::uint8_t>(count);
            base[i] = static_cast<std::uint8_t>(n);
            for (unsigned j = 0; j < i; ++j)
                if (rows[j] >= count && state.matrix_index(static_cast<std::uint8_t>(1 + j)) == row) {
                    base[i] = base[j];
                    break;
                }
            if (base[i] == n) {
                std::memcpy(draw_rows[n].data(), xf + row * 4, count * 16);
                n += count;
            }
            latches[(i + 1) / 3] |= std::uint32_t{base[i]} << ((i + 1) % 3 * 8);
        }
        draw_row_count = n;
    }
    // For vertices that carry their own matrix indices.
    void full_matrix_rows(const State& state) {
        const auto* xf = state.xf_data();
        std::memcpy(draw_rows.data(), xf, 64 * 16);
        for (unsigned i = 0; i < 32; ++i) {
            std::memcpy(draw_rows[64 + i].data(), xf + 0x400 + i * 3, 12);
            draw_rows[64 + i][3] = 0.0f;
        }
        draw_row_count = transform_matrix_rows;
    }
    // Offset 0 for a draw without rows, inside the padded uniforms.
    std::uint32_t matrix_block() {
        if (!draw_row_count) {
            uniform_reach = std::max(uniform_reach, transform_matrix_bytes);
            return 0;
        }
        const std::size_t bytes = std::size_t{draw_row_count} * 16;
        if (last_matrices.valid && last_matrices.segment == clock.segment && last_matrices.count == draw_row_count &&
            !std::memcmp(uniforms.data() + last_matrices.offset, draw_rows.data(), bytes))
            return last_matrices.offset;
        const auto offset = append_block(draw_rows.data(), bytes, transform_matrix_bytes);
        last_matrices = {true, clock.segment, draw_row_count, offset};
        ++stats.uniform_blocks;
        return offset;
    }
    std::uint32_t shared_offset(const State& state, const Program& p, std::uint64_t latch_used) {
        if (last_shared.valid && last_shared.segment == clock.segment && last_shared.program == &p &&
            last_shared.registers == state.xf_register_revision() &&
            last_shared.lights == state.xf_post_light_revision() && last_shared.latch == latch_used)
            return last_shared.offset;
        auto* built = reinterpret_cast<std::uint8_t*>(&built_block) + transform_shared_offset;
        auto* current = reinterpret_cast<std::uint8_t*>(&shared_block) + transform_shared_offset;
        direct_transform_shared(state, p.plan->transform, built_block);
        if (latch_used)
            for (unsigned k = 0; k < 9; ++k) built_block.latched_normal[k / 3][k % 3] = latch[k];
        std::uint32_t offset = last_shared.offset;
        if (!(last_shared.valid && last_shared.segment == clock.segment &&
              !std::memcmp(built, current, transform_shared_bytes))) {
            std::memcpy(current, built, transform_shared_bytes);
            offset = append_block(built, transform_shared_bytes, transform_shared_bytes);
            ++stats.shared_blocks;
        }
        last_shared = {true, clock.segment, state.xf_register_revision(), state.xf_post_light_revision(), latch_used,
                       &p,   offset};
        return offset;
    }
    std::uint32_t post_offset(const State& state, const Program& p) {
        const auto rows = transform_post_rows(p.plan->transform);
        if (!rows) return no_block;
        if (last_post.valid && last_post.segment == clock.segment && last_post.rows == rows &&
            last_post.lights == state.xf_post_light_revision())
            return last_post.offset;
        const auto* xf = state.xf_data();
        for (unsigned row = 0; row < 64; ++row)
            if ((rows >> row) & 1) std::memcpy(built_block.post[row].data(), xf + 0x500 + row * 4, 16);
        std::uint32_t offset = last_post.offset;
        if (!(last_post.valid && last_post.segment == clock.segment &&
              !std::memcmp(built_block.post.data(), shared_block.post.data(), transform_post_bytes))) {
            shared_block.post = built_block.post;
            offset = append_block(shared_block.post.data(), transform_post_bytes, transform_post_bytes);
            ++stats.shared_blocks;
        }
        last_post = {true, clock.segment, state.xf_post_light_revision(), rows, offset};
        return offset;
    }
    std::vector<std::uint8_t> batch_vertices, expansion;
    void textures_changed() {
        last_textures.valid = false;
        batch.valid = false;
    }
    GLint uniform_alignment = 256;

    Impl(GlesDirectLimits l, FramebufferFetch f, Target t) : limits(l), fetch(f), target(std::move(t)) {
        if (!target.format) throw std::invalid_argument("direct renderer requires an EFB format callback");
        run_gl(
            [this] {
                glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &uniform_alignment);
                if (uniform_alignment <= 0) uniform_alignment = 256;
                linker.emplace(limits, fetch, [this](const auto& words) { return internal_sources(words); });
                renderer.emplace(target, pass, *linker, vertex_arrays);
            },
            true);
    }
    ~Impl() {
        streams.clear();
        geometries.clear();
        try {
            run_gl(
                [this] {
                    objects.run_all();
                    programs.destroy();
                    for (const auto& t : textures)
                        if (t->name) glDeleteTextures(1, &t->name);
                    for (const auto& s : samplers) glDeleteSamplers(1, &s.second);
                    for (const auto& c : copies) {
                        glDeleteFramebuffers(1, &c.second.framebuffer);
                        glDeleteTextures(1, &c.second.texture);
                    }
                    for (const auto& c : shadowed) {
                        glDeleteFramebuffers(1, &c.framebuffer);
                        glDeleteTextures(1, &c.texture);
                    }
                    for (const auto& s : spare_targets) {
                        glDeleteFramebuffers(1, &s.framebuffer);
                        glDeleteTextures(1, &s.texture);
                    }
                    for (const auto& c : crops) {
                        glDeleteFramebuffers(1, &c.framebuffer);
                        glDeleteTextures(1, &c.texture);
                        if (c.palette) glDeleteTextures(1, &c.palette);
                    }
                    if (palette_program) glDeleteProgram(palette_program);
                    if (compose_program) glDeleteProgram(compose_program);
                    geometries.destroy_arenas();
                    vertex_arrays.destroy();
                    objects.destroy_names();
                    if (renderer) renderer->destroy();
                },
                true);
        } catch (...) {
        }
    }
    // After all earlier work, on the thread that owns the context.
    void run_gl(std::function<void()> op, bool wait) {
        sync_stats::Context ctx(sync_stats::context("gl: segment"));
        if (target.execute) target.execute(std::move(op), wait);
        else op();
    }
    void settle_copy(GLuint texture) {
        if (target.settle_copy) target.settle_copy(texture);
    }
    // rows are in pack_matrix_rows order.
    void append_instance_rows(const TransformVector* rows, bool normal) {
        const auto at = uniforms.size();
        uniforms.resize(at + transform_instance_rows * 16);
        std::memcpy(uniforms.data() + at, rows, 48);
        if (normal) std::memcpy(uniforms.data() + at + 48, rows + 3, 48);
        else std::memset(uniforms.data() + at + 48, 0, 48);
    }
    bool same_state(std::uint32_t a, std::uint32_t b) const {
        if (a == b) return true;
        const auto& x = states[a];
        const auto& y = states[b];
        return x.expanded == y.expanded && x.tev == y.tev &&
               (x.raster == y.raster || x.groups.raster == y.groups.raster ||
                raster_states[x.raster] == raster_states[y.raster]) &&
               (x.textures == y.textures || *x.textures == *y.textures);
    }
    // Instances the previous record when only the position and normal matrix differ.
    struct {
        bool open = false;
        std::uint32_t record = 0, base = 0;
        unsigned pn = 0;
    } instance_group;
    bool join_instances(Program& p, const State& state, const Draw& draw, const GeometryDraw& geometry,
                        std::uint32_t count, std::uint32_t low, std::uint32_t high,
                        const std::array<std::uint32_t, 3>& latches, const UniformBlocks& blocks) {
        if (!p.instanceable || records.empty() || geometry.format.matrices) return false;
        const unsigned pn = state.matrix_index(0);
        if (pn > 61) return false;
        const bool normal = transform_reads_normal_matrix(p.plan->transform);
        const unsigned instance_rows = normal ? 6 : 3;
        auto& last = records.back();
        const auto index = static_cast<std::uint32_t>(records.size() - 1);
        const bool grouped = instance_group.open && instance_group.record == index;
        // Games rewrite unchanged state between draws, so plans are compared by content.
        if (!last.resident || !(last.program == &p || (grouped && last.program == p.instanced)) ||
            !same_state(last.state, last_state.index) || last.textures != last_textures.textures ||
            last.samplers != last_textures.samplers || last.latches != latches ||
            last.geometry.buffer != geometry.buffer || last.geometry.base_vertex != geometry.base_vertex ||
            last.geometry.index_offset != geometry.index_offset ||
            last.geometry.short_indices != geometry.short_indices || last.geometry.split != geometry.split ||
            last.geometry.static_offset != geometry.static_offset ||
            last.geometry.dynamic_offset != geometry.dynamic_offset || last.geometry.format != geometry.format ||
            last.count != count || last.low != low || last.high != high || last.blocks.shared != blocks.shared ||
            last.blocks.post != blocks.post)
            return false;
        if (grouped && (instance_group.pn != pn || last.instances >= transform_instance_limit ||
                        uniforms.size() != std::size_t{last.instance_offset} +
                                               std::size_t{last.instances} * transform_instance_rows * 16))
            return false;
        const std::size_t bytes = std::size_t{draw_row_count} * 16;
        if (!grouped && (last.instances || last.blocks.matrices + bytes > uniforms.size())) return false;
        // The same program and latches pack the same rows, but the texgen rows can differ.
        const auto* base = uniforms.data() + (grouped ? instance_group.base : last.blocks.matrices);
        if (std::memcmp(base + instance_rows * 16, draw_rows.data() + instance_rows, bytes - instance_rows * 16))
            return false;
        if (!grouped) {
            Program* variant = programs.instanced(p, state, draw, latch_components);
            if (!variant) return false;
            const auto first = (uniforms.size() + uniform_alignment - 1) / uniform_alignment * uniform_alignment;
            uniforms.resize(first);
            instance_group = {true, index, last.blocks.matrices, pn};
            last.program = variant;
            last.instance_offset = static_cast<std::uint32_t>(first);
            last.instances = 1;
            std::array<TransformVector, 6> first_rows;
            std::memcpy(first_rows.data(), uniforms.data() + last.blocks.matrices, instance_rows * 16);
            append_instance_rows(first_rows.data(), normal);
        }
        append_instance_rows(draw_rows.data(), normal);
        ++last.instances;
        ++stats.draws;
        ++stats.instanced_draws;
        return true;
    }
    inline static const std::vector<std::uint32_t> palette_words{internal_program_word, 0, 0, 0},
        compose_words{internal_program_word, 0, 1, 0};
    std::optional<GlesInternalPrograms::Sources> internal_sources(const std::vector<std::uint32_t>& words) const {
        if (words == palette_words) return GlesInternalPrograms::Sources{palette_vertex, palette_fragment};
        if (words == compose_words) return GlesInternalPrograms::Sources{palette_vertex, compose_fragment};
        return target.internal_sources ? target.internal_sources(words) : std::nullopt;
    }
    void evicted(std::unique_ptr<Program> program) {
        const auto* p = program.get();
        if (batch.program == p) batch.valid = false;
        for (auto& ways : state_plans)
            for (auto& cached : ways)
                if (cached.program == p) cached.program = nullptr;
        // Its address may come back.
        if (last_uniform.program == p) last_uniform.valid = false;
        if (last_shared.program == p) last_shared.valid = false;
        last_alpha.program = nullptr;
        // Queued segments may still draw with it.
        objects.retire([retired = std::shared_ptr<Program>(std::move(program))] {
            if (retired->linked.name) glDeleteProgram(retired->linked.name);
        });
    }
    // Culled draws request their program too, so it is built before the model enters the view.
    void warm(Program& p) {
        if (p.warmed_segment == clock.segment) return;
        p.warmed_segment = clock.segment;
        warming.push_back(&p);
    }
    GLuint sampler(const TextureSampler& s) {
        const bool fast = limits.shading == DirectShading::fast;
        std::uint32_t key = std::uint32_t(s.wrap_s) | (std::uint32_t(s.wrap_t) << 2) |
                            (std::uint32_t(s.min_filter) << 4) | (std::uint32_t(s.linear_magnification) << 7);
        if (fast) key |= (std::uint32_t(s.min_lod_sixteenths) << 8) | (std::uint32_t(s.max_lod_sixteenths) << 20);
        for (const auto& entry : samplers)
            if (entry.first == key) return entry.second;
        const GLuint name = objects.take(GlKind::sampler);
        objects.create([name, s, fast] {
            glSamplerParameteri(name, GL_TEXTURE_MIN_FILTER, min_filter(s.min_filter));
            glSamplerParameteri(name, GL_TEXTURE_MAG_FILTER, s.linear_magnification ? GL_LINEAR : GL_NEAREST);
            glSamplerParameteri(name, GL_TEXTURE_WRAP_S, wrap(s.wrap_s));
            glSamplerParameteri(name, GL_TEXTURE_WRAP_T, wrap(s.wrap_t));
            if (fast) {
                glSamplerParameterf(name, GL_TEXTURE_MIN_LOD, s.min_lod_sixteenths / 16.0f);
                glSamplerParameterf(name, GL_TEXTURE_MAX_LOD, s.max_lod_sixteenths / 16.0f);
            }
        });
        samplers.emplace_back(key, name);
        return name;
    }
    void upload(Texture& entry, std::shared_ptr<const TextureSnapshot> image) {
        const auto& levels = image->levels();
        objects.retire_texture(entry.name);
        stats.texture_bytes -= entry.bytes;
        entry.bytes = 0;
        for (const auto& level : levels) entry.bytes += level.rgba.size();
        entry.name = objects.take(GlKind::texture);
        objects.create([name = entry.name, image] {
            sync_stats::Task timed("seg: texture upload");
            const auto& levels = image->levels();
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, name);
            glTexStorage2D(GL_TEXTURE_2D, static_cast<GLsizei>(levels.size()), GL_RGBA8, levels[0].width,
                           levels[0].height);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
            glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
            for (unsigned lod = 0; lod < levels.size(); ++lod) {
                const auto& level = levels[lod];
                glTexSubImage2D(GL_TEXTURE_2D, static_cast<GLint>(lod), 0, 0, level.width, level.height, GL_RGBA,
                                GL_UNSIGNED_BYTE, level.rgba.data());
            }
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(levels.size() - 1));
        });
        stats.texture_bytes += entry.bytes;
        ++stats.texture_uploads;
        const auto& last = levels.back();
        entry.source_bytes = last.source_offset + last.source_size;
    }
    GLuint texture(const State& state, unsigned map, const TextureDescriptor& d, MemoryReader& memory,
                   TextureCmprModel cmpr) {
        ++stats.texture_lookups;
        TextureKey key;
        key.address = d.address;
        key.image = d.bp_words[2];
        const auto filter = static_cast<unsigned>(d.sampler.min_filter);
        if (filter != 0 && filter != 4) {
            unsigned width = d.width, height = d.height, count = 0;
            const unsigned last = (d.sampler.max_lod_sixteenths + 15u) / 16u;
            for (unsigned lod = 0; lod <= last; ++lod) {
                ++count;
                if (width == 1 && height == 1) break;
                width = std::max(1u, width / 2);
                height = std::max(1u, height / 2);
            }
            key.levels = count;
        } else key.levels = 1;
        if (const auto bytes = palette_bytes(d.format)) {
            key.palette = d.bp_words[6];
            // Unloaded 32-byte chunks hash as a marker; decoding rejects references to them.
            scratch.assign(bytes + bytes / 32, 0);
            for (std::size_t chunk = 0; chunk < bytes / 32; ++chunk)
                scratch[bytes + chunk] =
                    state.read_palette(d.palette_offset + chunk * 32, scratch.data() + chunk * 32, 32);
            key.palette_hash = hash_bytes(scratch.data(), scratch.size());
        }
        if (d.format == TextureFormat::cmpr) key.model = cmpr;
        composing.clear();
        if (!copies.empty() || !shadowed.empty())
            if (const auto name = resident(state, d, key.levels, memory, key.palette_hash)) return name;
        const std::uint64_t fields[] = {key.address, key.image,        key.levels,
                                        key.palette, key.palette_hash, static_cast<std::uint64_t>(key.model)};
        const auto key_hash = hash_bytes(reinterpret_cast<const std::uint8_t*>(fields), sizeof fields);
        Texture* entry = nullptr;
        const auto range = texture_index.equal_range(key_hash);
        for (auto it = range.first; it != range.second; ++it)
            if (it->second->key == key) {
                entry = it->second;
                break;
            }
        auto content = [&](Texture& t) {
            ByteView view = memory.view(d.address, t.source_bytes);
            if (!view.data || view.size != t.source_bytes) {
                scratch.resize(t.source_bytes);
                if (!memory.copy(d.address, scratch.data(), t.source_bytes))
                    throw std::runtime_error("GX texture source read failed");
                view = {scratch.data(), scratch.size()};
                t.pointer = nullptr;
            } else t.pointer = view.data;
            stats.texture_hash_bytes += view.size;
            return hash_bytes(view.data, view.size);
        };
        auto generation_of = [&](const Texture& t) {
            return t.pointer ? memory.source_identity(t.pointer, t.source_bytes).generation : 0;
        };
        // Redecodes only the changed tile rows of a large texture. Not while the open segment samples it: the write
        // would run before that segment's draws.
        auto update_rows = [&](Texture& t, std::uint64_t hash) {
            if (t.key.levels != 1 || t.source_bytes < (256u << 10) || palette_bytes(d.format)) return false;
            const ByteView now = t.segment == clock.segment ? ByteView{} : memory.view(d.address, t.source_bytes);
            unsigned tile_width = 0, tile_height = 0, tile_bytes = 0;
            if (!now.data || now.size != t.source_bytes ||
                !texture_tile(d.format, tile_width, tile_height, tile_bytes)) {
                t.shadow.clear();
                return false;
            }
            const std::size_t row_bytes = std::size_t{(d.width + tile_width - 1u) / tile_width} * tile_bytes;
            std::size_t first = 0, last = now.size - row_bytes;
            if (t.shadow.size() == now.size) {
                first = now.size;
                last = 0;
                for (std::size_t at = 0; at < now.size; at += row_bytes)
                    if (std::memcmp(t.shadow.data() + at, now.data + at, row_bytes)) {
                        first = std::min(first, at);
                        last = at;
                    }
            } else t.shadow.resize(now.size);
            if (first <= last) {
                std::memcpy(t.shadow.data() + first, now.data + first, last + row_bytes - first);
                const unsigned y = static_cast<unsigned>(first / row_bytes) * tile_height;
                const unsigned height = static_cast<unsigned>((last - first) / row_bytes + 1) * tile_height;
                std::vector<std::uint8_t> rgba;
                if (!decode_texture_rows(d, cmpr, t.shadow.data(), y, height, rgba)) {
                    t.shadow.clear();
                    return false;
                }
                const auto rows = static_cast<GLsizei>(rgba.size() / 4 / d.width);
                objects.create([name = t.name, y, width = GLsizei(d.width), rows, rgba = std::move(rgba)] {
                    sync_stats::Task timed("seg: texture rows");
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D, name);
                    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
                    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
                    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, static_cast<GLint>(y), width, rows, GL_RGBA, GL_UNSIGNED_BYTE,
                                    rgba.data());
                });
                ++stats.texture_row_updates;
                stats.texture_row_texels += std::size_t{d.width} * static_cast<std::size_t>(rows);
            }
            t.content = hash;
            return true;
        };
        auto decode = [&](Texture& t) {
            const auto captured = capture_texture(state, static_cast<std::uint8_t>(map), memory, cmpr, {}, nullptr);
            if (!captured) throw std::runtime_error(captured.message);
            upload(t, captured.snapshot);
            t.content = content(t);
        };
        if (entry) {
            if (limits.verify_textures || entry->validated != clock.frame) {
                const auto generation = generation_of(*entry);
                const bool full = limits.verify_textures || !generation || entry->volatile_data ||
                                  generation != entry->generation || ((clock.frame + (entry->key_hash & 15)) & 15) == 0;
                if (full) {
                    ++stats.texture_validations;
                    const auto hash = content(*entry);
                    if (hash != entry->content) {
                        ++stats.texture_mutations;
                        if (generation && generation == entry->generation) {
                            entry->volatile_data = true;
                            unreported.note(WriteCheck::texture, d.address, entry->source_bytes);
                        }
                        if (!update_rows(*entry, hash)) decode(*entry);
                    }
                    entry->generation = generation_of(*entry);
                }
                entry->validated = clock.frame;
            }
        } else {
            auto created = std::make_unique<Texture>();
            created->key = key;
            created->key_hash = key_hash;
            decode(*created);
            created->generation = generation_of(*created);
            created->validated = clock.frame;
            entry = created.get();
            textures.push_back(std::move(created));
            texture_index.emplace(key_hash, entry);
        }
        entry->used = ++sequence;
        entry->segment = clock.segment;
        const auto name = composing.empty() ? entry->name : compose(entry->name, entry->content, d);
        evict_textures();
        return name;
    }
    std::vector<std::map<std::uint32_t, GlesResidentCopy>::iterator> overlapping(std::uint32_t begin,
                                                                                 std::size_t bytes) {
        std::vector<std::map<std::uint32_t, GlesResidentCopy>::iterator> found;
        auto it = copies.lower_bound(begin > widest ? std::uint32_t(begin - widest) : 0u);
        for (; it != copies.end() && it->first < std::uint64_t{begin} + bytes; ++it)
            if (std::uint64_t{it->first} + it->second.bytes > begin) found.push_back(it);
        return found;
    }
    static bool owns_any(const GlesResidentCopy& c, std::uint32_t begin, std::size_t bytes) {
        const auto from = std::max<std::uint64_t>(begin, c.token),
                   to = std::min<std::uint64_t>(std::uint64_t{begin} + bytes, std::uint64_t{c.token} + c.bytes);
        return from < to && c.owns(std::size_t(from - c.token), std::size_t(to - c.token));
    }
    void materialize(const GlesResidentCopy& c) {
        const bool known = c.overwritten;
        target.materialize(c);
        if (c.overwritten && !known) note_overwritten(c);
        ++stats.materialized;
        // Before any later use of the target.
        retire_shadowed(c);
        invalidate_pointer(c.destination, c.bytes);
    }
    void materialize(std::map<std::uint32_t, GlesResidentCopy>::iterator it) {
        drop_crops(it->first);
        materialize(it->second);
        copies.erase(it);
    }
    void log_materialize_case(const TextureDescriptor& d, unsigned levels,
                              const std::vector<std::map<std::uint32_t, GlesResidentCopy>::iterator>& found) {
        static std::set<std::string> seen;
        for (auto it : found) {
            const auto& c = it->second;
            const auto& p = c.plan;
            unsigned tile_width = 4, tile_height = 4, tile_bytes = 32;
            texture_tile(d.format, tile_width, tile_height, tile_bytes);
            std::string why;
            if (found.size() != 1) why += "several-copies ";
            if (it->first != d.address) why += "address ";
            if (levels != 1) why += "mips ";
            if (static_cast<unsigned>(d.format) != texture_copy_sample_format(p)) why += "format ";
            if (d.width > p.destination_width() || d.height > p.destination_height()) why += "larger-than-copy ";
            if (p.stride != std::size_t{(d.width + tile_width - 1u) / tile_width} * tile_bytes) why += "stride ";
            if (!c.intact()) why += "not-intact ";
            char text[512];
            std::snprintf(
                text, sizeof text,
                "materialize case: sample addr=0x%08x fmt=%u %ux%u levels=%u palfmt=%u tlut=0x%08x lod=[%u,%u] | copy token=0x%08x bytes=%zu "
                "fmt=%u rect=(%d,%d %dx%d) half=%d out=%dx%d stride=%zu rgba6=%d depth=%d lum=%d filter=%d,%d,%d | why: %s",
                unsigned(d.address), unsigned(d.format), unsigned(d.width), unsigned(d.height), levels,
                unsigned(d.palette_format), unsigned(d.bp_words[6]), unsigned(d.sampler.min_lod_sixteenths),
                unsigned(d.sampler.max_lod_sixteenths), unsigned(it->first), c.bytes, p.format, p.x, p.y, p.width,
                p.height, int(p.half_scale), p.destination_width(), p.destination_height(), p.stride, int(p.rgba6),
                int(p.depth), int(p.luminance), p.filter[0], p.filter[1], p.filter[2], why.c_str());
            if (seen.insert(text).second) std::fprintf(stderr, "%s\n", text);
        }
    }
    // A written-back copy compares all its memory, so once a frame; a later CPU write is seen in the next frame.
    bool intact(const GlesResidentCopy& c) {
        if (c.expected && c.verified == clock.frame) return true;
        if (!holds(c)) return false;
        if (c.expected) c.verified = clock.frame;
        return true;
    }
    // intact() without the once-a-frame limit.
    bool holds(const GlesResidentCopy& c) {
        if (c.intact()) return true;
        if (!c.overwritten) note_overwritten(c);
        c.overwritten = true;
        return false;
    }
    void note_overwritten(const GlesResidentCopy& c) { unreported.note(WriteCheck::copy, c.token, c.bytes); }
    GLuint resident(const State& state, const TextureDescriptor& d, unsigned levels, MemoryReader& memory,
                    std::uint64_t palette_hash) {
        const auto bytes = texture_source_bytes(d, levels);
        auto found = overlapping(d.address, bytes);
        found.erase(std::remove_if(found.begin(), found.end(),
                                   [&](auto it) { return !owns_any(it->second, d.address, bytes); }),
                    found.end());
        const bool older = std::any_of(shadowed.begin(), shadowed.end(),
                                       [&](const GlesResidentCopy& c) { return owns_any(c, d.address, bytes); });
        if (found.empty() && !older) return 0;
        if (found.size() == 1 && !older) {
            const auto& c = found[0]->second;
            const auto& p = c.plan;
            unsigned tile_width = 4, tile_height = 4, tile_bytes = 32;
            texture_tile(d.format, tile_width, tile_height, tile_bytes);
            const unsigned width = p.destination_width(), height = p.destination_height();
            // With equal strides, texel (x, y) of a lookup no larger than the copy is the copy's texel (x, y).
            if (found[0]->first == d.address && levels == 1 &&
                static_cast<unsigned>(d.format) == texture_copy_sample_format(p) && d.width <= width &&
                d.height <= height && p.stride == std::size_t{(d.width + tile_width - 1u) / tile_width} * tile_bytes &&
                intact(c)) {
                ++stats.resident_hits;
                if (d.width == width && d.height == height) return c.texture;
                return crop(found[0]->first, c, d.width, d.height);
            }
            if (found[0]->first == d.address && static_cast<unsigned>(d.format) == texture_copy_sample_format(p) &&
                texture_copy_extends(p, d, levels) && intact(c)) {
                ++stats.resident_hits;
                return extend(found[0]->first, c, d, memory);
            }
            // CI4 and CI8 tile like I4 and I8, so with equal strides the copy's value at (x, y) is the index there.
            const auto sample = texture_copy_sample_format(p);
            const bool indices = (d.format == TextureFormat::ci8 && sample == unsigned(TextureFormat::i8)) ||
                                 (d.format == TextureFormat::ci4 && sample == unsigned(TextureFormat::i4));
            if (indices && found[0]->first == d.address && levels == 1 && d.width <= width && d.height <= height &&
                p.stride == std::size_t{(d.width + 7u) / 8u} * 32u && intact(c)) {
                ++stats.resident_hits;
                return palette_lookup(state, found[0]->first, c, d, palette_hash);
            }
        }
        const char* refused = composable(d, levels, bytes);
        if (!refused) return 0;
        ++stats.resident_fallbacks;
        if (sync_stats::enabled()) log_compose_refusal(d, levels, refused);
        if (older) {
            sync_stats::Context ctx("materialize: texture overlaps shadowed copy");
            for (auto it = shadowed.begin(); it != shadowed.end();) {
                if (!owns_any(*it, d.address, bytes)) {
                    ++it;
                    continue;
                }
                materialize(*it);
                it = shadowed.erase(it);
            }
            if (found.empty()) {
                textures_changed();
                publish();
                return 0;
            }
        }
        sync_stats::Context ctx("materialize: texture not a plain copy match");
        if (sync_stats::enabled()) log_materialize_case(d, levels, found);
        for (auto it : found) materialize(it);
        textures_changed();
        publish();
        return 0;
    }
    // Fills composing, oldest first, with each overlapping copy's place in the lookup, or returns why it cannot.
    const char* composable(const TextureDescriptor& d, unsigned levels, std::size_t bytes) {
        composing.clear();
        if (levels != 1) return "mips";
        unsigned tile_width = 4, tile_rows = 4, tile_bytes = 32;
        switch (d.format) {
        case TextureFormat::i4:
            tile_width = 8;
            tile_rows = 8;
            break;
        case TextureFormat::i8:
        case TextureFormat::ia4: tile_width = 8; break;
        case TextureFormat::ia8:
        case TextureFormat::rgb565:
        case TextureFormat::rgb5a3: break;
        case TextureFormat::rgba8: tile_bytes = 64; break;
        default: return "format";
        }
        const std::int64_t stride = std::int64_t{(d.width + tile_width - 1u) / tile_width} * tile_bytes;
        const auto meets = [&](const GlesResidentCopy& c) {
            const bool contiguous = !c.rows.count || c.rows.bytes >= c.rows.stride;
            for (std::size_t row = 0; row < (contiguous ? 1 : c.rows.count); ++row) {
                const std::uint64_t from = std::uint64_t{c.token} + (contiguous ? 0 : row * c.rows.stride);
                const std::uint64_t to = from + (contiguous ? c.bytes : c.rows.bytes);
                if (from < std::uint64_t{d.address} + bytes && d.address < to) return true;
            }
            return false;
        };
        const auto add = [&](const GlesResidentCopy& c) -> const char* {
            if (!meets(c)) return nullptr;
            if (texture_copy_sample_format(c.plan) != static_cast<unsigned>(d.format)) return "copy format";
            if (std::int64_t(c.plan.stride) != stride) return "stride";
            if (c.written) return "transfer";
            const auto offset = std::int64_t{c.token} - std::int64_t{d.address};
            const auto row = offset >= 0 ? offset / stride : -((-offset + stride - 1) / stride);
            const auto column = offset - row * stride;
            if (column % tile_bytes || column + std::int64_t(c.rows.bytes ? c.rows.bytes : c.bytes) > stride)
                return "tile";
            if (!intact(c)) return "overwritten";
            composing.push_back({c.serial, c.texture, int(column / tile_bytes * tile_width), int(row * tile_rows),
                                 c.plan.destination_width(), c.plan.destination_height()});
            return nullptr;
        };
        for (const auto& c : shadowed)
            if (const auto why = add(c)) {
                composing.clear();
                return why;
            }
        for (auto it : overlapping(d.address, bytes))
            if (const auto why = add(it->second)) {
                composing.clear();
                return why;
            }
        if (composing.empty()) return "none";
        std::sort(composing.begin(), composing.end(),
                  [](const Placed& a, const Placed& b) { return a.serial < b.serial; });
        return nullptr;
    }
    void log_compose_refusal(const TextureDescriptor& d, unsigned levels, const char* why) {
        static std::set<std::string> seen;
        char text[256];
        std::snprintf(text, sizeof text, "compose refused: sample addr=0x%08x fmt=%u %ux%u levels=%u | why: %s",
                      unsigned(d.address), unsigned(d.format), unsigned(d.width), unsigned(d.height), levels, why);
        if (seen.insert(text).second) std::fprintf(stderr, "%s\n", text);
    }
    void publish() {
        std::vector<ResidentRanges::Range> next;
        next.reserve(copies.size() + shadowed.size());
        for (const auto& c : copies) {
            const auto destination = reinterpret_cast<std::uintptr_t>(c.second.destination);
            next.emplace_back(destination, destination + c.second.bytes);
        }
        for (const auto& c : shadowed) {
            const auto destination = reinterpret_cast<std::uintptr_t>(c.destination);
            std::size_t from = 0;
            for (const auto& r : c.covered) {
                if (from < r.first) next.emplace_back(destination + from, destination + r.first);
                from = std::max(from, r.second);
            }
            if (from < c.bytes) next.emplace_back(destination + from, destination + c.bytes);
        }
        published.publish(std::move(next));
    }
    // The bytes [from, to) of c in the range; false when c owns none there.
    static bool reached(const GlesResidentCopy& c, std::uintptr_t begin, std::size_t size, std::size_t& from,
                        std::size_t& to) {
        const auto destination = reinterpret_cast<std::uintptr_t>(c.destination);
        const auto first = std::max(begin, destination), last = std::min(begin + size, destination + c.bytes);
        if (first >= last) return false;
        from = first - destination;
        to = last - destination;
        return c.owns(from, to);
    }
    void before_read(std::uintptr_t begin, std::size_t size) {
        ++stats.dma_settled;
        bool changed = false;
        std::size_t from = 0, to = 0;
        for (auto it = shadowed.begin(); it != shadowed.end();) {
            if (!reached(*it, begin, size, from, to)) {
                ++it;
                continue;
            }
            sync_stats::Context ctx("materialize: dma read");
            materialize(*it);
            it = shadowed.erase(it);
            changed = true;
        }
        for (auto it = copies.begin(); it != copies.end();) {
            if (!reached(it->second, begin, size, from, to)) {
                ++it;
                continue;
            }
            sync_stats::Context ctx("materialize: dma read");
            materialize(it++);
            changed = true;
        }
        if (changed) {
            textures_changed();
            publish();
        }
    }
    // As if a newer copy owned the written bytes.
    void before_write(std::uintptr_t begin, std::size_t size) {
        ++stats.dma_settled;
        bool changed = false;
        std::size_t from = 0, to = 0;
        for (auto it = shadowed.begin(); it != shadowed.end();) {
            if (!reached(*it, begin, size, from, to)) {
                ++it;
                continue;
            }
            changed = true;
            ++stats.dma_overwritten;
            it->written = true;
            if (it->cover(from, to)) {
                retire_shadowed(*it);
                it = shadowed.erase(it);
            } else ++it;
        }
        for (auto it = copies.begin(); it != copies.end();) {
            if (!reached(it->second, begin, size, from, to)) {
                ++it;
                continue;
            }
            changed = true;
            ++stats.dma_overwritten;
            if (it->second.cover(from, to)) {
                retire_target(it->second);
                it = copies.erase(it);
                continue;
            }
            drop_crops(it->first);
            it->second.written = true;
            shadowed.push_back(std::move(it->second));
            it = copies.erase(it);
        }
        while (shadowed.size() > max_shadowed) {
            sync_stats::Context ctx("materialize: shadow limit");
            materialize(shadowed.front());
            shadowed.erase(shadowed.begin());
        }
        if (changed) {
            textures_changed();
            publish();
        }
    }
    void invalidate_pointer(const std::uint8_t* begin, std::size_t size) {
        for (auto& t : textures)
            if (!t->pointer || (t->pointer < begin + size && begin < t->pointer + t->source_bytes)) {
                t->validated = 0;
                t->generation = 0;
            }
        textures_changed();
    }
    // Leaves target bound to texture unit 0.
    static void copy_swizzle(GLuint from, GLuint target) {
        static constexpr GLenum channels[] = {GL_TEXTURE_SWIZZLE_R, GL_TEXTURE_SWIZZLE_G, GL_TEXTURE_SWIZZLE_B,
                                              GL_TEXTURE_SWIZZLE_A};
        GLint swizzle[4];
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, from);
        for (unsigned i = 0; i < 4; ++i) glGetTexParameteriv(GL_TEXTURE_2D, channels[i], &swizzle[i]);
        glBindTexture(GL_TEXTURE_2D, target);
        for (unsigned i = 0; i < 4; ++i) glTexParameteri(GL_TEXTURE_2D, channels[i], swizzle[i]);
    }
    // On Mali's vendor driver glCopyTexSubImage2D waits for the source's pass to finish; a blit is queued.
    void blit_rows(GLuint source, GLuint destination, unsigned width, unsigned first, unsigned count) {
        GLint read = 0, draw = 0;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
        const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
        glDisable(GL_SCISSOR_TEST);
        pass.bind(GL_READ_FRAMEBUFFER, source);
        pass.bind(GL_DRAW_FRAMEBUFFER, destination);
        glBlitFramebuffer(0, GLint(first), GLint(width), GLint(first + count), 0, GLint(first), GLint(width),
                          GLint(first + count), GL_COLOR_BUFFER_BIT, GL_NEAREST);
        pass.drawn();
        pass.bind(GL_READ_FRAMEBUFFER, GLuint(read));
        pass.bind(GL_DRAW_FRAMEBUFFER, GLuint(draw));
        if (scissor) glEnable(GL_SCISSOR_TEST);
    }
    GLuint crop(std::uint32_t token, const GlesResidentCopy& c, unsigned width, unsigned height) {
        for (const auto& k : crops)
            if (k.token == token && k.kind == CropKind::crop && k.width == width && k.height == height)
                return k.texture;
        const auto t = target_of(int(width), int(height));
        crops.push_back({token, width, height, t.texture, t.framebuffer});
        objects.create([this, source = GLuint(c.framebuffer), from = GLuint(c.texture), texture = t.texture,
                        framebuffer = t.framebuffer, width, height] {
            sync_stats::Task timed("seg: crop copy");
            settle_copy(from);
            copy_swizzle(from, texture);
            blit_rows(source, framebuffer, width, 0, height);
        });
        ++stats.resident_crops;
        return t.texture;
    }
    GLuint extend(std::uint32_t token, const GlesResidentCopy& c, const TextureDescriptor& d, MemoryReader& memory) {
        const auto tail_offset = texture_copy_bytes(c.plan), tail_bytes = texture_copy_tail_bytes(c.plan, d);
        ByteView view = memory.view(d.address + std::uint32_t(tail_offset), tail_bytes);
        if (!view.data || view.size != tail_bytes) {
            scratch.resize(tail_bytes);
            if (!memory.copy(d.address + std::uint32_t(tail_offset), scratch.data(), tail_bytes))
                throw std::runtime_error("GX texture source read failed");
            view = {scratch.data(), scratch.size()};
        }
        const auto hash = hash_bytes(view.data, view.size);
        for (auto it = crops.begin(); it != crops.end(); ++it) {
            if (it->token != token || it->kind != CropKind::extend || it->width != d.width || it->height != d.height)
                continue;
            if (it->key == hash) return it->texture;
            retire_crop(it);
            break;
        }
        const auto t = target_of(int(d.width), int(d.height));
        crops.push_back({token, d.width, d.height, t.texture, t.framebuffer, hash, CropKind::extend});
        auto rows = std::make_shared<std::vector<std::uint8_t>>(decode_texture_copy_tail(c.plan, d, view));
        const unsigned first = unsigned(c.plan.destination_height()), width = d.width;
        objects.create([this, source = GLuint(c.framebuffer), from = GLuint(c.texture), texture = t.texture,
                        framebuffer = t.framebuffer, width, first, rows] {
            sync_stats::Task timed("seg: extend copy");
            settle_copy(from);
            copy_swizzle(from, texture);
            // Before the blit: an upload into a texture with queued GPU writes would wait for them.
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
            glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, GLint(first), GLsizei(width),
                            GLsizei(rows->size() / (std::size_t(width) * 4)), GL_RGBA, GL_UNSIGNED_BYTE, rows->data());
            blit_rows(source, framebuffer, width, 0, first);
        });
        ++stats.resident_crops;
        return t.texture;
    }
    // Draws all of a made texture with unit 0 active, and restores the framebuffer bindings.
    template <class Commands>
    void draw_target(GLuint texture, GLuint framebuffer, GLsizei width, GLsizei height, Commands draw) {
        // Spare targets keep the swizzle of their last use.
        glBindTexture(GL_TEXTURE_2D, texture);
        set_swizzle(GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA);
        glBindSampler(0, 0);
        GLint read_binding = 0, draw_binding = 0;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_binding);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_binding);
        // The segment that follows sets all of its own raster state.
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_DITHER);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        pass.bind(GL_FRAMEBUFFER, framebuffer);
        glViewport(0, 0, width, height);
        const GLenum output = GL_COLOR_ATTACHMENT0;
        glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &output);
        glBindVertexArray(0);
        draw();
        pass.bind(GL_READ_FRAMEBUFFER, GLuint(read_binding));
        pass.bind(GL_DRAW_FRAMEBUFFER, GLuint(draw_binding));
    }
    GLuint palette_lookup(const State& state, std::uint32_t token, const GlesResidentCopy& c,
                          const TextureDescriptor& d, std::uint64_t palette_hash) {
        const std::uint64_t fields[] = {palette_hash, d.bp_words[6], static_cast<std::uint64_t>(d.format)};
        const auto key = hash_bytes(reinterpret_cast<const std::uint8_t*>(fields), sizeof fields);
        const auto same = [&](const Crop& k) {
            return k.token == token && k.kind == CropKind::palette && k.width == d.width && k.height == d.height;
        };
        unsigned held = 0;
        for (const auto& k : crops)
            if (same(k)) {
                if (k.key == key) return k.texture;
                ++held;
            }
        // Palette animation keeps making new palettes.
        if (held >= 4) retire_crop(std::find_if(crops.begin(), crops.end(), same));
        const unsigned entries = d.format == TextureFormat::ci4 ? 16 : 256;
        auto colors = std::make_shared<std::vector<std::uint8_t>>(std::size_t{entries} * 4);
        std::array<std::uint8_t, 32> line{};
        for (unsigned i = 0; i < entries / 16; ++i) {
            // The CPU path rejects lookups that reach an unloaded TLUT line.
            if (!state.read_palette(d.palette_offset + i * 32, line.data(), line.size())) line.fill(0);
            for (unsigned e = 0; e < 16; ++e) {
                const auto rgba = decode_palette_entry(d.palette_format, line.data() + e * 2);
                std::copy(rgba.begin(), rgba.end(), colors->data() + (std::size_t{i} * 16 + e) * 4);
            }
        }
        const auto t = target_of(int(d.width), int(d.height));
        const GLuint palette = objects.take(GlKind::texture);
        crops.push_back({token, d.width, d.height, t.texture, t.framebuffer, key, CropKind::palette, palette});
        // I4 copies hold their value times 17, I8 copies the value itself.
        const float scale = d.format == TextureFormat::ci4 ? 15.0f : 255.0f;
        objects.create([this, from = GLuint(c.texture), texture = t.texture, framebuffer = t.framebuffer, palette,
                        entries, colors, scale, width = GLsizei(d.width), height = GLsizei(d.height)] {
            sync_stats::Task timed("seg: palette lookup");
            settle_copy(from);
            if (!palette_program) {
                palette_program = linker->link_internal(palette_words, palette_vertex, palette_fragment);
                glUseProgram(palette_program);
                glUniform1i(glGetUniformLocation(palette_program, "uIndices"), 0);
                glUniform1i(glGetUniformLocation(palette_program, "uPalette"), 1);
                palette_scale = glGetUniformLocation(palette_program, "uScale");
            }
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, palette);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, GLsizei(entries), 1);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
            glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, GLsizei(entries), 1, GL_RGBA, GL_UNSIGNED_BYTE, colors->data());
            glBindSampler(1, 0);
            glActiveTexture(GL_TEXTURE0);
            draw_target(texture, framebuffer, width, height, [&] {
                glUseProgram(palette_program);
                glUniform1f(palette_scale, scale);
                glBindTexture(GL_TEXTURE_2D, from);
                pass.draw_full_viewport();
            });
            gl_check("resident copy palette lookup");
        });
        ++stats.resident_palettes;
        return t.texture;
    }
    static constexpr const char* palette_vertex =
        "#version 300 es\n"
        "void main(){vec2 p=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));gl_Position=vec4(p*2.0-1.0,0.0,1.0);}\n";
    static constexpr const char* palette_fragment =
        "#version 300 es\nprecision highp float;\n"
        "uniform highp sampler2D uIndices;\nuniform highp sampler2D uPalette;\nuniform float uScale;\n"
        "layout(location=0) out vec4 color;\n"
        "void main(){\n"
        " int i=int(texelFetch(uIndices,ivec2(gl_FragCoord.xy),0).r*uScale+0.5);\n"
        " color=texelFetch(uPalette,ivec2(i,0),0);\n}\n";
    GLuint palette_program = 0;
    GLint palette_scale = -1;
    // The memory texture with the copies in composing drawn over it.
    GLuint compose(GLuint base, std::uint64_t content, const TextureDescriptor& d) {
        std::vector<std::uint64_t> fields{base, content, static_cast<std::uint64_t>(d.format)};
        for (const auto& p : composing) fields.push_back(p.serial);
        const auto key =
            hash_bytes(reinterpret_cast<const std::uint8_t*>(fields.data()), fields.size() * sizeof fields[0]);
        ++stats.resident_hits;
        ++stats.resident_composed;
        for (auto it = crops.begin(); it != crops.end(); ++it) {
            if (it->token != d.address || it->kind != CropKind::compose || it->width != d.width ||
                it->height != d.height)
                continue;
            if (it->key == key) {
                it->used = clock.frame;
                return it->texture;
            }
            retire_crop(it);
            break;
        }
        const auto t = target_of(int(d.width), int(d.height));
        crops.push_back(
            {d.address, d.width, d.height, t.texture, t.framebuffer, key, CropKind::compose, 0, clock.frame});
        // A source's texel (x, y) lands at (x + left, y + top), clipped to the box.
        struct Part {
            GLuint texture;
            GLint left, top;
            std::array<GLint, 4> box;
        };
        auto parts = std::make_shared<std::vector<Part>>();
        parts->push_back({base, 0, 0, {0, 0, GLint(d.width), GLint(d.height)}});
        for (const auto& p : composing) {
            const int left = std::max(p.left, 0), top = std::max(p.top, 0);
            const int right = std::min(p.left + p.width, int(d.width)),
                      bottom = std::min(p.top + p.height, int(d.height));
            if (left < right && top < bottom)
                parts->push_back({p.texture, p.left, p.top, {left, top, right - left, bottom - top}});
        }
        objects.create([this, parts, texture = t.texture, framebuffer = t.framebuffer, width = GLsizei(d.width),
                        height = GLsizei(d.height)] {
            sync_stats::Task timed("seg: compose copies");
            for (const auto& part : *parts) settle_copy(part.texture);
            if (!compose_program) {
                compose_program = linker->link_internal(compose_words, palette_vertex, compose_fragment);
                glUseProgram(compose_program);
                glUniform1i(glGetUniformLocation(compose_program, "uSource"), 0);
                compose_offset = glGetUniformLocation(compose_program, "uOffset");
            }
            glActiveTexture(GL_TEXTURE0);
            draw_target(texture, framebuffer, width, height, [&] {
                glUseProgram(compose_program);
                glEnable(GL_SCISSOR_TEST);
                for (const auto& part : *parts) {
                    glBindTexture(GL_TEXTURE_2D, part.texture);
                    glUniform2i(compose_offset, part.left, part.top);
                    glScissor(part.box[0], part.box[1], part.box[2], part.box[3]);
                    pass.draw_full_viewport();
                }
                glDisable(GL_SCISSOR_TEST);
            });
            gl_check("resident copy composition");
        });
        return t.texture;
    }
    // Unused for two frames: their sources changed or are gone.
    void prune_compositions() {
        for (auto it = crops.begin(); it != crops.end();)
            it = it->kind == CropKind::compose && it->used + 2 < clock.frame ? retire_crop(it) : std::next(it);
    }
    static constexpr const char* compose_fragment =
        "#version 300 es\nprecision highp float;\n"
        "uniform highp sampler2D uSource;\nuniform ivec2 uOffset;\n"
        "layout(location=0) out vec4 color;\n"
        "void main(){ color=texelFetch(uSource,ivec2(gl_FragCoord.xy)-uOffset,0); }\n";
    GLuint compose_program = 0;
    GLint compose_offset = -1;
    void drop_crops(std::uint32_t token) {
        for (auto it = crops.begin(); it != crops.end();) {
            if (it->token != token) {
                ++it;
                continue;
            }
            it = retire_crop(it);
        }
    }
    std::vector<Crop>::iterator retire_crop(std::vector<Crop>::iterator it) {
        retire_target(int(it->width), int(it->height), it->texture, it->framebuffer);
        objects.retire_texture(it->palette);
        return crops.erase(it);
    }
    void retire_target(const GlesResidentCopy& c) {
        drop_crops(c.token);
        retire_target(int(c.plan.destination_width()), int(c.plan.destination_height()), c.texture, c.framebuffer);
    }
    void retire_target(int width, int height, GLuint texture, GLuint framebuffer) {
        spare_targets.push_back({width, height, texture, framebuffer, clock.frame});
        spare_bytes += std::size_t(width) * std::size_t(height) * 4;
        // A spare waits two frames before reuse, so a frame's small copies and large compositions must all fit, or each
        // frame recreates them.
        while (spare_bytes > (std::size_t{32} << 20) || spare_targets.size() > 512) {
            const auto& oldest = spare_targets.front();
            spare_bytes -= std::size_t(oldest.width) * std::size_t(oldest.height) * 4;
            objects.retire_texture(oldest.texture);
            objects.retire_framebuffer(oldest.framebuffer);
            spare_targets.erase(spare_targets.begin());
        }
    }
    void retire_shadowed(const GlesResidentCopy& c) {
        retire_target(int(c.plan.destination_width()), int(c.plan.destination_height()), c.texture, c.framebuffer);
    }
    GlesDirect::ResidentTarget resident_copy(const TextureCopy& p, std::uint32_t token, std::uint8_t* destination,
                                             std::size_t capacity, std::uint64_t write_back, bool landed) {
        const auto bytes = texture_copy_bytes(p);
        const auto rows = texture_copy_rows(p);
        const bool contiguous = rows.bytes >= rows.stride;
        // f(from, to) for the bytes of c that each tile row of this copy writes, until f returns true.
        const auto meets = [&](const GlesResidentCopy& c, auto f) {
            for (std::size_t row = 0; row < (contiguous ? 1 : rows.count); ++row) {
                const std::uint64_t begin = std::uint64_t{token} + (contiguous ? 0 : row * rows.stride);
                const std::uint64_t end =
                    contiguous ? std::uint64_t{token} + bytes
                               : std::min<std::uint64_t>(begin + rows.bytes, std::uint64_t{token} + bytes);
                const auto from = std::max<std::uint64_t>(begin, c.token),
                           to = std::min<std::uint64_t>(end, std::uint64_t{c.token} + c.bytes);
                if (from < to && f(std::size_t(from - c.token), std::size_t(to - c.token))) return true;
            }
            return false;
        };
        // Cells of one atlas interleave their tile rows without meeting.
        for (auto it : overlapping(token, bytes)) {
            const auto& c = it->second;
            if (it->first != token && !meets(c, [&](std::size_t from, std::size_t to) { return c.owns(from, to); }))
                continue;
            drop_crops(it->first);
            shadowed.push_back(std::move(it->second));
            copies.erase(it);
        }
        for (auto it = shadowed.begin(); it != shadowed.end();) {
            if (!meets(*it, [&](std::size_t from, std::size_t to) { return it->cover(from, to); })) {
                ++it;
                continue;
            }
            retire_shadowed(*it);
            it = shadowed.erase(it);
        }
        while (shadowed.size() > max_shadowed) {
            sync_stats::Context ctx("materialize: shadow limit");
            materialize(shadowed.front());
            shadowed.erase(shadowed.begin());
        }
        const auto t = target_of(p.destination_width(), p.destination_height());
        widest = std::max(widest, bytes);
        auto& entry = copies[token];
        entry = {token, bytes, t.texture, t.framebuffer, p, destination, capacity};
        entry.rows = rows;
        entry.serial = ++serials;
        if (write_back || landed) {
            entry.write_back = write_back;
            entry.expected = std::make_shared<const std::vector<std::uint8_t>>(destination, destination + bytes);
            entry.verified = clock.frame;
            entry.landed = landed;
        } else if (limits.stamp_resident_copies) {
            entry.stamp = ++stamps;
            entry.write_stamps();
        }
        invalidate_pointer(destination, bytes);
        textures_changed();
        publish();
        ++stats.resident_copies;
        return t;
    }
    bool holds_copy(const TextureCopy& p, std::uint32_t token, const std::uint8_t* destination,
                    const std::uint8_t* contents) const {
        const auto it = copies.find(token);
        if (it == copies.end()) return false;
        const auto& c = it->second;
        const auto& q = c.plan;
        return c.landed && c.expected && c.covered.empty() && c.destination == destination && p.width == q.width &&
               p.height == q.height && p.format == q.format && p.stride == q.stride && p.rgba6 == q.rgba6 &&
               p.half_scale == q.half_scale && p.depth == q.depth && p.luminance == q.luminance &&
               std::memcmp(contents, c.expected->data(), c.bytes) == 0 &&
               std::memcmp(contents, destination, c.bytes) == 0;
    }
    GlesDirect::ResidentTarget target_of(int width, int height) {
        GLuint texture = 0, framebuffer = 0;
        for (auto it = spare_targets.begin(); it != spare_targets.end(); ++it)
            if (it->width == width && it->height == height && it->frame + 2 <= clock.frame) {
                texture = it->texture;
                framebuffer = it->framebuffer;
                spare_bytes -= std::size_t(width) * std::size_t(height) * 4;
                spare_targets.erase(it);
                break;
            }
        if (!texture) {
            texture = objects.take(GlKind::texture);
            framebuffer = objects.take(GlKind::framebuffer);
            objects.create([this, texture, framebuffer, width, height] {
                sync_stats::Task timed("seg: copy target");
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, texture);
                glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
                pass.bind(GL_FRAMEBUFFER, framebuffer);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
                if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                    throw std::runtime_error("resident texture-copy framebuffer is incomplete");
            });
        }
        return {texture, framebuffer};
    }
    bool land_write_back(std::uint32_t token, std::uint64_t write_back, std::vector<std::uint8_t> texels,
                         bool encoded) {
        GlesResidentCopy* c = nullptr;
        const auto it = copies.find(token);
        if (it != copies.end() && it->second.write_back == write_back) c = &it->second;
        for (auto& s : shadowed)
            if (!c && s.write_back == write_back) c = &s;
        if (!c || c->landed || !holds(*c) || (encoded && texels.size() != c->bytes)) return false;
        if (encoded)
            c->each_owned([&](std::size_t from, std::size_t to) {
                std::memcpy(c->destination + from, texels.data() + from, to - from);
                return true;
            });
        else c->store(texels);
        // intact() compares only the uncovered bytes, which now equal the encoded texels.
        if (encoded) c->expected = std::make_shared<const std::vector<std::uint8_t>>(std::move(texels));
        else c->expected = std::make_shared<const std::vector<std::uint8_t>>(c->destination, c->destination + c->bytes);
        c->landed = true;
        c->verified = clock.frame;
        invalidate_pointer(c->destination, c->bytes);
        return true;
    }
    void release(std::uint32_t token, std::size_t bytes) {
        for (auto it : overlapping(token, bytes)) {
            retire_target(it->second);
            copies.erase(it);
        }
        for (auto it = shadowed.begin(); it != shadowed.end();) {
            if (it->token < std::uint64_t{token} + bytes && token < std::uint64_t{it->token} + it->bytes) {
                retire_shadowed(*it);
                it = shadowed.erase(it);
            } else ++it;
        }
        textures_changed();
        publish();
    }
    void evict_textures() {
        while (textures.size() > limits.textures || stats.texture_bytes > limits.texture_bytes) {
            const bool in_use_fits =
                textures.size() <= limits.textures && stats.texture_bytes <= limits.texture_bytes_in_use;
            if (in_use_fits && textures_in_use == clock.frame) return;
            auto oldest = textures.end();
            for (auto it = textures.begin(); it != textures.end(); ++it)
                if ((*it)->segment != clock.segment && (oldest == textures.end() || (*it)->used < (*oldest)->used))
                    oldest = it;
            if (oldest == textures.end()) return; // Everything is pending.
            if ((*oldest)->validated + 1 >= clock.frame && in_use_fits) {
                textures_in_use = clock.frame;
                return;
            }
            const auto range = texture_index.equal_range((*oldest)->key_hash);
            for (auto it = range.first; it != range.second; ++it)
                if (it->second == oldest->get()) {
                    texture_index.erase(it);
                    break;
                }
            objects.retire_texture((*oldest)->name);
            stats.texture_bytes -= (*oldest)->bytes;
            textures.erase(oldest);
            textures_changed();
        }
    }
    std::optional<StripTile> strip_tile() const {
        if (!first_covers || records.empty() || records.size() > 8 || target.divisor != 1 || !target.strip_tile)
            return {};
        const auto& first = raster_states[states[records[0].state].raster].raster;
        if (first.scissor.width > EfbLayout::width / 2) return {};
        const StripTile tile{first.scissor, first.depth_test && first.depth_write};
        for (const auto& r : records) {
            const auto& raster = raster_states[states[r.state].raster].raster;
            const auto& s = raster.scissor;
            // Range-adjusted fog reads the pixel's column.
            if (!r.program->plan->fast || !raster.strip || raster.split || raster.fog.range ||
                (raster.depth_test && raster.depth_compare != 7 && !tile.depth) ||
                (raster.depth_test && raster.depth_write && !tile.depth) || s.x < first.scissor.x ||
                s.y < first.scissor.y || s.x + s.width > first.scissor.x + first.scissor.width ||
                s.y + s.height > first.scissor.y + first.scissor.height)
                return {};
        }
        if (fast_alpha_test(records[0].program->plan->tev)) return {};
        return tile;
    }
    bool rejects_every_fragment(const State& state, const Program& program) {
        if (!program.rejectable) return false;
        if (last_alpha.bp == state.bp_revision() && last_alpha.program == &program) return last_alpha.rejects;
        const auto& plan = *program.plan;
        const bool writes_depth_first = plan.early_depth && (state.bp(0x40) & 16);
        last_alpha = {state.bp_revision(), &program,
                      !writes_depth_first && alpha_test_always_fails(plan.tev, capture_tev_uniforms(state))};
        return last_alpha.rejects;
    }
    bool draw_batched(Program& base, const State& state, const Draw& draw, MemoryReader& memory,
                      TextureCmprModel cmpr) {
        const auto format = stream_format(draw.layout);
        const bool expanded = line_point(draw);
        if (draw.merged() || (!expanded && draw.vertex_count > 64)) return false;
        if (format.matrices) {
            if (!expanded) return false;
            const auto& indices = draw.layout.matrix_indices;
            for (unsigned i = 0; i < base.plan->transform.texgen_count; ++i)
                if (indices[1 + i]) return false;
        }
        const unsigned pn = state.matrix_index(0);
        if (pn > 61) return false;
        const auto& transform = base.plan->transform;
        for (unsigned i = 0; i < transform.texgen_count; ++i) {
            if (transform.texgens[i].type >= 2) continue;
            const unsigned row = state.matrix_index(static_cast<std::uint8_t>(1 + i));
            if (row + 3 > pn && row < pn + 3) return false;
        }
        Program* p = programs.batched(base, state, draw);
        if (!p) return false;
        auto setup = expanded ? line_point_setup(state, *p->plan, draw.primitive) : LinePointSetup{};
        // A line thinner than a rendered pixel would break up.
        if (target.divisor > 1) setup.size = std::max(setup.size, float(target.divisor));
        std::uint32_t planned_index;
        const auto status = plan_state(state, *p, cmpr, planned_index, expanded);
        if (!status) {
            if (status.error == DrawError::guard_band && misses_scissor(state, draw, memory, array_views)) {
                ++stats.culled_draws;
                return true;
            }
            throw std::runtime_error(status.message);
        }
        if (!(batch.valid && batch.program == p && batch.segment == clock.segment && batch.frame == clock.frame &&
              batch.state == planned_index && batch.expanded == expanded && !limits.verify_textures)) {
            std::array<GLuint, 8> names{}, samplers_used{};
            const auto planned = state_view(planned_index);
            for (unsigned map = 0; map < 8; ++map)
                if (p->plan->maps & (1u << map)) {
                    names[map] = texture(state, map, planned.textures[map], memory, cmpr);
                    samplers_used[map] = sampler(planned.textures[map].sampler);
                }
            batch = {true,
                     clock.segment,
                     clock.frame,
                     p,
                     planned_index,
                     names,
                     samplers_used,
                     expanded,
                     batched_zero_alpha_exact(*p->plan, planned.raster_state) ? batched_zero_alpha : 0u};
        }
        // Batched programs ignore position and normal matrices and most material lanes, so blocks that differ there are
        // shared.
        std::array<std::uint32_t, 3> latches;
        pack_matrix_rows(state, p->plan->transform, true, latches);
        const UniformBlocks blocks{matrix_block(), shared_offset(state, *p, 0), post_offset(state, *p)};
        // The batched vertex has no normals. With vertex materials, colour c holds what channel c reads, including its
        // register material parts.
        const auto materials = p->plan->vertex_materials;
        auto batched = format;
        batched.normal_vectors = 0;
        batched.matrices = false;
        if (materials) batched.colors = 3;
        batched.registers = true;
        batched.stride = static_cast<std::uint16_t>(batched.texcoord_offset(8) + 32);
        std::array<std::array<std::uint8_t, 4>, 2> material{};
        std::array<unsigned, 2> color_source{};
        for (unsigned c = 0; c < 2; ++c) {
            const auto word = state.xf(static_cast<std::uint16_t>(0x100c + c));
            material[c] = {
                {std::uint8_t(word >> 24), std::uint8_t(word >> 16), std::uint8_t(word >> 8), std::uint8_t(word)}};
            color_source[c] = transform_vertex_color_source(transform, c);
        }
        const std::size_t color_bytes = format.texcoord_offset(0) - format.color_offset(0);
        const std::size_t texcoord_bytes = format.texcoord_offset(8) - format.texcoord_offset(0);
        if (runs.empty() || runs.back().format != batched) {
            const auto base_offset = (vertices.size() + 15) & ~std::size_t{15};
            vertices.resize(base_offset);
            runs.push_back({batched, static_cast<std::uint32_t>(base_offset), 0});
        }
        auto& run = runs.back();
        const auto low = run.vertices;
        batch_vertices.clear();
        const auto result = expanded
                                ? append_stream_records(state, draw, memory, format, batch_vertices)
                                : streams.append(state, draw, memory, format, batch_vertices, indices, run.vertices);
        if (!result) throw std::runtime_error(result.message);
        const auto registers = capture_tev_uniforms(state).registers;
        static_assert(sizeof registers == 32, "four signed RGBA registers");
        float m[12];
        std::memcpy(m, state.xf_data() + pn * 4, sizeof m);
        StreamEyeTransform eye_transform(m);
        unsigned row = pn;
        Box eye_bounds{{INFINITY, INFINITY, INFINITY, -INFINITY, -INFINITY, -INFINITY}};
        static const bool verify_eye = std::getenv("STARLET_VERIFY_STREAM") != nullptr;
        auto& target = expanded ? expansion : vertices;
        const auto at = expanded ? 0 : vertices.size();
        target.resize(at + std::size_t{result.vertices} * batched.stride);
        for (std::uint32_t v = 0; v < result.vertices; ++v) {
            auto* out = target.data() + at + std::size_t{v} * batched.stride;
            const auto* in = batch_vertices.data() + std::size_t{v} * format.stride;
            float position[3];
            std::memcpy(position, in, sizeof position);
            if (const unsigned index = format.matrices ? in[format.matrix_offset()] & 63u : row; index != row) {
                row = index;
                std::memcpy(m, state.xf_data() + row * 4, sizeof m);
                eye_transform = StreamEyeTransform(m);
            }
            float eye[3];
            eye_transform.apply(position, eye);
            if (verify_eye) {
                float reference[3];
                for (unsigned k = 0; k < 3; ++k)
                    reference[k] =
                        m[k * 4] * position[0] + m[k * 4 + 1] * position[1] + m[k * 4 + 2] * position[2] + m[k * 4 + 3];
                if (std::memcmp(reference, eye, sizeof eye))
                    throw std::runtime_error("SIMD eye transform differs from scalar");
            }
            for (unsigned k = 0; k < 3; ++k) {
                eye_bounds[k] = std::min(eye_bounds[k], eye[k]);
                eye_bounds[3 + k] = std::max(eye_bounds[3 + k], eye[k]);
            }
            std::memcpy(out, eye, sizeof eye);
            if (!materials) std::memcpy(out + batched.color_offset(0), in + format.color_offset(0), color_bytes);
            else
                for (unsigned c = 0; c < 2; ++c) {
                    auto* color = out + batched.color_offset(c);
                    if (color_source[c] < transform_white)
                        std::memcpy(color, in + format.color_offset(color_source[c]), 4);
                    else std::memset(color, 255, 4);
                    if (materials & (1u << c)) std::memcpy(color, material[c].data(), 3);
                    if (materials & (4u << c)) color[3] = material[c][3];
                }
            std::memcpy(out + batched.texcoord_offset(0), in + format.texcoord_offset(0), texcoord_bytes);
            std::memcpy(out + batched.register_offset(), registers.data(), sizeof registers);
        }
        auto added = result.vertices;
        auto added_indices = result.indices;
        const auto vertex_end = vertices.size();
        if (expanded) {
            const auto quads = expand_lines_points(draw.primitive, expansion.data(), result.vertices, batched, setup,
                                                   vertices, indices, run.vertices);
            added = quads.vertices;
            added_indices = quads.indices;
        }
        const auto first = expanded ? vertex_end : at;
        const auto fog = p->plan->fog;
        const bool flat_fog = limits.vertex_fog && !expanded && (fog & 7) && !(fog & 16) && !p->plan->z_texture.op &&
                              one_fog(state, state_view(planned_index).raster, eye_bounds[5], eye_bounds[2]);
        Program& drawn = programs.variant(*p, state, draw, batch.options | (flat_fog ? batched_vertex_fog : 0u));
        static constexpr float identity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        if (added_indices &&
            outside_clip(state, identity,
                         expanded ? bounds(vertices.data() + first, added, batched.stride) : eye_bounds)) {
            vertices.resize(first);
            indices.resize(indices.size() - added_indices);
            ++stats.culled_draws;
            warm(drawn);
            return true;
        }
        if (records.empty())
            first_covers = !expanded && covers_scissor(state, vertices.data() + at, added, added_indices,
                                                       batched.stride, state_view(batch.state).raster_state);
        run.vertices += added;
        stats.vertex_bytes += std::size_t{added} * batched.stride;
        ++stats.draws;
        ++stats.batched_draws;
        if (batch.options & batched_zero_alpha) ++stats.zero_alpha_draws;
        if (flat_fog) ++stats.vertex_fog_draws;
        if (added_indices)
            push_record(drawn, static_cast<std::uint32_t>(indices.size() - added_indices), added_indices, low,
                        low + added - 1, latches, batch.state, blocks, batch.textures, batch.samplers);
        check_segment();
        return true;
    }
    void draw(const State& state, const Draw& draw, MemoryReader& memory, TextureCmprModel cmpr) {
        // Also the vertices of draws culled or skipped below.
        if (draw.layout.normal.mode != AttributeMode::none) {
            LatchedNormal captured;
            if (const auto count = capture_normal(state, draw, memory, captured)) {
                // A narrower capture keeps an earlier one's remaining components.
                if (latch_pending && count < pending_latch.count) resolve_latch();
                pending_latch = captured;
                latch_pending = true;
                latch_components = std::max<std::uint8_t>(latch_components, static_cast<std::uint8_t>(count));
            }
        }
        if (zero_area(draw)) {
            ++stats.zero_area;
            return;
        }
        // From the positions alone, before any program, state or conversion work.
        if (Box box; !line_point(draw) && position_box(state, draw, memory, array_views, box) &&
                     outside_clip(state, state.matrix_index(0), box)) {
            ++stats.culled_draws;
            return;
        }
        auto& p = programs.find(state, draw, latch_components);
        if (rejects_every_fragment(state, p)) {
            ++stats.culled_draws;
            Program* const batched = p.batchable ? programs.batched(p, state, draw) : nullptr;
            warm(batched ? *batched : p);
            return;
        }
        if (line_point(draw)) {
            if (!p.batchable || !draw_batched(p, state, draw, memory, cmpr))
                throw std::runtime_error(
                    "GX lines and points need a fast unlit program without per-vertex texture matrices");
            return;
        }
        if (p.batchable && draw_batched(p, state, draw, memory, cmpr)) return;
        const auto format = stream_format(draw.layout);
        // First, so draws outside the clip volume skip all state work.
        GeometryCache::Lookup lookup;
        if (limits.geometries && geometries.cacheable(draw)) {
            lookup = geometries.find(state, draw, memory, format);
            const auto* cached = lookup.entry;
            if (cached && cached->boxed && outside_clip(state, state.matrix_index(0), cached->box)) {
                ++stats.culled_draws;
                warm(p);
                return;
            }
        }
        if (last_state.valid && last_state.bp == state.bp_revision() && last_state.xf == state.xf_register_revision() &&
            last_state.segment == clock.segment && last_state.program == &p && last_state.cmpr == cmpr) {
            ++stats.state_hits;
            ++stats.state_reuses;
        } else {
            std::uint32_t planned_index;
            const auto status = plan_state(state, p, cmpr, planned_index);
            if (!status) {
                if (status.error == DrawError::guard_band && misses_scissor(state, draw, memory, array_views)) {
                    ++stats.culled_draws;
                    return;
                }
                throw std::runtime_error(status.message);
            }
            last_state = {true, state.bp_revision(), state.xf_register_revision(), clock.segment, &p, planned_index,
                          cmpr};
        }
        if (p.plan->transform.latched_normal) resolve_latch();
        const std::uint64_t latch_used = p.plan->transform.latched_normal ? latch_revision + 1 : 0;
        const bool full = format.matrices;
        const bool uniform_current = last_uniform.valid && last_uniform.memory == state.xf_memory_revision() &&
                                     last_uniform.registers == state.xf_register_revision() &&
                                     last_uniform.indices == state.matrix_index_revision() &&
                                     last_uniform.segment == clock.segment && last_uniform.latch == latch_used &&
                                     last_uniform.program == &p && last_uniform.full == full;
        UniformBlocks blocks;
        std::array<std::uint32_t, 3> latches{};
        if (uniform_current) {
            blocks = last_uniform.blocks;
            latches = last_uniform.latches;
        } else {
            if (full) full_matrix_rows(state);
            else pack_matrix_rows(state, p.plan->transform, false, latches);
            blocks.shared = shared_offset(state, p, latch_used);
            blocks.post = post_offset(state, p);
        }
        const auto planned = state_view(last_state.index);
        if (limits.verify_textures || !(last_textures.valid && last_textures.bp == state.bp_revision() &&
                                        last_textures.segment == clock.segment && last_textures.frame == clock.frame &&
                                        last_textures.program == &p)) {
            last_textures.textures.fill(0);
            last_textures.samplers.fill(0);
            for (unsigned map = 0; map < 8; ++map)
                if (p.plan->maps & (1u << map)) {
                    last_textures.textures[map] = texture(state, map, planned.textures[map], memory, cmpr);
                    last_textures.samplers[map] = sampler(planned.textures[map].sampler);
                    last_textures.palettes[map] = palette_generation(state, planned.textures[map]);
                }
            last_textures.valid = true;
            last_textures.bp = state.bp_revision();
            last_textures.segment = clock.segment;
            last_textures.frame = clock.frame;
            last_textures.program = &p;
        }
        if (const auto* cached = lookup.entry; !uniform_current && cached && cached->clusters.empty()) {
            const GeometryDraw resident{cached->buffer, cached->format, cached->base_vertex, cached->index_offset,
                                        cached->short_indices};
            if (join_instances(p, state, draw, resident, cached->index_count, cached->vertex_base,
                               cached->vertex_base + cached->vertex_count - 1, latches, blocks)) {
                last_uniform.valid = false;
                return check_segment();
            }
        }
        if (!uniform_current) {
            blocks.matrices = matrix_block();
            last_uniform = {true,
                            state.xf_memory_revision(),
                            state.xf_register_revision(),
                            state.matrix_index_revision(),
                            clock.segment,
                            latch_used,
                            &p,
                            full,
                            blocks,
                            latches};
        }
        if (runs.empty() || runs.back().format != format) {
            const auto base = (vertices.size() + 15) & ~std::size_t{15};
            vertices.resize(base);
            runs.push_back({format, static_cast<std::uint32_t>(base), 0});
        }
        if (lookup.cache) {
            Geometry* g = lookup.entry;
            if (!g) {
                g = geometries.insert(state, draw, memory, lookup.hash, format);
                if (!g) {
                    const auto& converted = geometries.converted();
                    auto& run = runs.back();
                    const auto low = run.vertices, first = static_cast<std::uint32_t>(indices.size());
                    const auto count = static_cast<std::uint32_t>(geometries.vertices().size() / format.stride);
                    vertices.insert(vertices.end(), geometries.vertices().begin(), geometries.vertices().end());
                    for (auto i : geometries.indices()) indices.push_back(i + low);
                    run.vertices += count;
                    stats.vertex_bytes += std::size_t{count} * format.stride;
                    ++stats.draws;
                    if (converted.indices)
                        push_record(p, first, converted.indices, low, low + count - 1, latches, last_state.index,
                                    blocks, last_textures.textures, last_textures.samplers);
                    return check_segment();
                }
            }
            ++stats.draws;
            GeometryDraw resident{g->buffer, g->format, g->base_vertex, g->index_offset, g->short_indices};
            // Exact vertex bounds, because drivers may shade the whole declared range for each draw.
            auto push = [&](std::uint32_t first, std::uint32_t count, std::uint32_t low, std::uint32_t high) {
                auto part = resident;
                part.index_offset += first * (g->short_indices ? 2 : 4);
                low += g->vertex_base;
                high += g->vertex_base;
                const auto follows = [&](const DrawRecord& last) {
                    auto next = last.geometry;
                    next.index_offset += last.count * (g->short_indices ? 2 : 4);
                    return next == part;
                };
                if (!records.empty()) {
                    auto& last = records.back();
                    if (last.resident && !last.instances && last.program == &p && last.state == last_state.index &&
                        last.blocks == blocks && last.latches == latches && last.textures == last_textures.textures &&
                        last.samplers == last_textures.samplers && follows(last) &&
                        raster_states[states[last.state].raster].raster.alpha_factors != 2) {
                        last.count += count;
                        last.low = std::min(last.low, low);
                        last.high = std::max(last.high, high);
                        return;
                    }
                }
                records.push_back({&p, true, part, last_state.index, blocks, 0, 0, count, low, high,
                                   last_textures.textures, last_textures.samplers, latches});
            };
            if (g->clusters.empty()) push(0, g->index_count, 0, g->vertex_count - 1);
            else {
                // Draws one culled cluster rather than splitting the run.
                const unsigned row = state.matrix_index(0);
                std::uint32_t begin = 0, end = 0, gap = 0, low = 0, high = 0;
                std::uint32_t pending_low = ~0u, pending_high = 0; // Of culled clusters inside the open run.
                bool open = false;
                for (const auto& cluster : g->clusters) {
                    if (!outside_clip(state, row, cluster.box)) {
                        if (open && gap > 1) {
                            push(begin, end - begin, low, high);
                            open = false;
                        }
                        if (!open) {
                            begin = cluster.first;
                            low = cluster.low;
                            high = cluster.high;
                        } else {
                            low = std::min({low, pending_low, cluster.low});
                            high = std::max({high, pending_high, cluster.high});
                        }
                        open = true;
                        end = cluster.first + cluster.count;
                        gap = 0;
                        pending_low = ~0u;
                        pending_high = 0;
                    } else {
                        ++stats.culled_clusters;
                        if (open) {
                            ++gap;
                            pending_low = std::min(pending_low, cluster.low);
                            pending_high = std::max(pending_high, cluster.high);
                        }
                    }
                }
                if (open) push(begin, end - begin, low, high);
            }
            return check_segment();
        }
        auto& run = runs.back();
        const auto low = run.vertices;
        const auto at = vertices.size();
        Box object_bounds;
        StreamCache::Entry* retained = nullptr;
        const auto result =
            streams.append(state, draw, memory, format, vertices, indices, run.vertices, &object_bounds, &retained);
        if (!result) throw std::runtime_error(result.message);
        if (result.indices && !format.matrices && outside_clip(state, state.matrix_index(0), object_bounds)) {
            vertices.resize(at);
            if (!retained) indices.resize(indices.size() - result.indices);
            ++stats.culled_draws;
            warm(p);
            return check_segment();
        }
        if (retained) {
            if (result.indices) {
                const auto geometry = streams.place(*retained, format);
                if (join_instances(p, state, draw, geometry, result.indices, 0, result.vertices - 1, latches, blocks))
                    return check_segment();
                records.push_back({&p, true, geometry, last_state.index, blocks, 0, 0, result.indices, 0,
                                   result.vertices - 1, last_textures.textures, last_textures.samplers, latches});
            }
            ++stats.draws;
            return check_segment();
        }
        run.vertices += result.vertices;
        stats.vertex_bytes += std::size_t{result.vertices} * format.stride;
        ++stats.draws;
        if (result.indices)
            push_record(p, static_cast<std::uint32_t>(indices.size() - result.indices), result.indices, low,
                        low + result.vertices - 1, latches, last_state.index, blocks, last_textures.textures,
                        last_textures.samplers);
        check_segment();
    }
    void push_record(Program& p, std::uint32_t first, std::uint32_t count, std::uint32_t low, std::uint32_t high,
                     const std::array<std::uint32_t, 3>& latches, std::uint32_t state, const UniformBlocks& blocks,
                     const std::array<GLuint, 8>& bound, const std::array<GLuint, 8>& samplers_used) {
        const auto run_index = static_cast<std::uint32_t>(runs.size() - 1);
        if (!records.empty()) {
            auto& last = records.back();
            if (!last.resident && last.program == &p && last.state == state && last.blocks == blocks &&
                last.run == run_index && last.textures == bound && last.samplers == samplers_used &&
                last.latches == latches && last.first + last.count == first) {
                last.count += count;
                last.high = high;
                return;
            }
        }
        records.push_back(
            {&p, false, {}, state, blocks, run_index, first, count, low, high, bound, samplers_used, latches});
    }
    void check_segment() {
        if (vertices.size() + streams.dynamic_vertices().size() + indices.size() * 4 + uniforms.size() >
            limits.segment_bytes)
            flush();
    }
    void flush(bool drop = false) {
        if (records.empty() && objects.empty() && warming.empty()) {
            reset_segment();
            return;
        }
        if (!drop && !records.empty()) ++rendered_flushes;
        streams.end_segment();
        const auto segment = spare_segments.take();
        auto& seg = *segment;
        seg.drop = drop;
        seg.tile = drop ? std::optional<StripTile>{} : strip_tile();
        objects.swap_creations(seg.before);
        seg.warm.swap(warming);
        seg.records.swap(records);
        seg.states.swap(states);
        seg.runs.swap(runs);
        seg.raster_states.swap(raster_states);
        seg.plans.swap(retired_plans);
        seg.mark_changes(clock.segment);
        if (uniforms.size() < uniform_reach) uniforms.resize(uniform_reach);
        stats.uniform_bytes += uniforms.size();
        seg.dynamic_vertices.swap(streams.dynamic_vertices());
        seg.vertices.swap(vertices);
        seg.uniforms.swap(uniforms);
        seg.indices.swap(indices);
        reset_segment();
        objects.swap_deletions(seg.after);
        run_gl(
            [this, segment] {
                renderer->execute(*segment);
                spare_segments.give_back(segment);
            },
            false);
    }
    void reset_segment() {
        vertices.clear();
        indices.clear();
        uniforms.clear();
        records.clear();
        states.clear();
        runs.clear();
        raster_states.clear();
        geometries.release_retired();
        ++clock.segment;
        first_covers = false;
        geometries.evict();
        last_state.valid = last_uniform.valid = false;
        uniform_reach = 0;
        instance_group.open = false;
        textures_changed();
        evict_textures();
        programs.evict();
    }
};

GlesDirect::GlesDirect(GlesDirectLimits limits, FramebufferFetch fetch, Target target)
    : impl_(std::make_unique<Impl>(limits, fetch, std::move(target))) {}
GlesDirect::~GlesDirect() = default;
void GlesDirect::draw(const State& state, const Draw& draw, MemoryReader& memory, TextureCmprModel cmpr) {
    impl_->draw(state, draw, memory, cmpr);
}
unsigned GlesDirect::link_internal(const std::vector<std::uint32_t>& words, const std::string& vertex,
                                   const std::string& fragment) {
    return impl_->linker->link_internal(words, vertex, fragment);
}
void GlesDirect::flush() { impl_->flush(); }
void GlesDirect::discard_draws() { impl_->flush(true); }
std::uint64_t GlesDirect::rendered_flushes() const { return impl_->rendered_flushes; }
std::uint64_t GlesDirect::strip_states() const { return impl_->strip_states; }
void GlesDirect::next_frame() {
    ++impl_->clock.frame;
    impl_->textures_changed();
    impl_->geometries.pack();
    impl_->prune_compositions();
}
void GlesDirect::invalidate(const void* data, std::size_t size) {
    impl_->invalidate_pointer(static_cast<const std::uint8_t*>(data), size);
}
GlesDirect::ResidentTarget GlesDirect::resident_copy(const TextureCopy& p, std::uint32_t token,
                                                     std::uint8_t* destination, std::size_t capacity,
                                                     std::uint64_t write_back, bool landed) {
    return impl_->resident_copy(p, token, destination, capacity, write_back, landed);
}
bool GlesDirect::holds_copy(const TextureCopy& p, std::uint32_t token, const std::uint8_t* destination,
                            const std::uint8_t* contents) const {
    return impl_->holds_copy(p, token, destination, contents);
}
bool GlesDirect::land_write_back(std::uint32_t token, std::uint64_t write_back, std::vector<std::uint8_t> texels,
                                 bool encoded) {
    return impl_->land_write_back(token, write_back, std::move(texels), encoded);
}
void GlesDirect::release(std::uint32_t token, std::size_t bytes) { impl_->release(token, bytes); }
void GlesDirect::before_read(const void* data, std::size_t size) {
    impl_->before_read(reinterpret_cast<std::uintptr_t>(data), size);
}
void GlesDirect::before_write(const void* data, std::size_t size) {
    impl_->before_write(reinterpret_cast<std::uintptr_t>(data), size);
}
bool GlesDirect::resident_in(const void* data, std::size_t size) const {
    return impl_->published.overlap(reinterpret_cast<std::uintptr_t>(data), size);
}
GlesProgramBuilderStats GlesDirect::program_builder() const {
    return impl_->linker ? impl_->linker->builder_stats() : GlesProgramBuilderStats{};
}

bool link_unready_program(bool requested, std::chrono::milliseconds waited, unsigned link_ms,
                          std::chrono::milliseconds since_link, unsigned interval_ms) {
    return requested && link_ms && waited.count() >= std::chrono::milliseconds::rep(link_ms) &&
           since_link.count() >= std::chrono::milliseconds::rep(interval_ms);
}

void GlesDirect::build_programs_in_background() {
    if (impl_->linker) impl_->linker->build_in_background();
}

const UnreportedWrites& GlesDirect::unreported_writes() const { return impl_->unreported; }
GlesDirectStats GlesDirect::stats() const {
    auto result = impl_->stats;
    result.textures = impl_->textures.size();
    result.geometries = impl_->geometries.size();
    result.programs = impl_->programs.size();
    if (impl_->linker) impl_->linker->report(result);
    if (impl_->renderer) impl_->renderer->report(result);
    return result;
}

}
