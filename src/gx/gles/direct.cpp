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
#include "normal_latch.hpp"
#include "program_linker.hpp"
#include "program_table.hpp"
#include "recording_clock.hpp"
#include "resident_copies.hpp"
#include "segment.hpp"
#include "segment_renderer.hpp"
#include "state_planner.hpp"
#include "stream_cache.hpp"
#include "transform_blocks.hpp"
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
    std::uint64_t rendered_flushes = 0;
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
                           [this](GLuint texture) {
                               if (target.settle_copy) target.settle_copy(texture);
                           },
                           vertex_arrays};
    UnreportedWrites unreported;
    ArrayViews array_views;
    GeometryCache geometries{limits, clock, stats, unreported, objects, array_views};
    StreamCache streams{limits, clock, stats, unreported, objects};
    ProgramTable programs{limits, fetch, clock, stats, [this](auto program) { evicted(std::move(program)); }};
    StatePlanner states{limits, clock, stats};
    TransformBlocks uniforms{clock, stats};
    NormalLatch latch;
    ResidentCopies copies{limits,
                          target,
                          pass,
                          clock,
                          stats,
                          unreported,
                          objects,
                          [this](const auto& words, const auto& vertex, const auto& fragment) {
                              return linker->link_internal(words, vertex, fragment);
                          },
                          [this](const std::uint8_t* begin, std::size_t size) { invalidate(begin, size); },
                          [this] { textures_changed(); }};
    std::optional<ProgramLinker> linker;
    std::optional<SegmentRenderer> renderer;
    std::vector<std::unique_ptr<Texture>> textures;
    std::unordered_multimap<std::uint64_t, Texture*> texture_index;
    std::vector<std::pair<std::uint32_t, GLuint>> samplers;
    std::vector<std::uint8_t> vertices, scratch;
    std::vector<std::uint32_t> indices;
    std::vector<DrawRecord> records;
    std::vector<VertexRun> runs;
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
    struct {
        bool valid = false;
        std::uint64_t bp = 0, segment = 0, frame = 0;
        const Program* program = nullptr;
        std::array<GLuint, 8> textures{}, samplers{};
    } last_textures;
    struct {
        bool valid = false;
        std::uint64_t segment = 0, frame = 0;
        const Program* program = nullptr;
        std::uint32_t state = 0;
        std::array<GLuint, 8> textures{}, samplers{};
        bool expanded = false;
        std::uint32_t options = 0;
    } batch;
    std::vector<std::uint8_t> batch_vertices, expansion;
    void textures_changed() {
        last_textures.valid = false;
        batch.valid = false;
    }

    Impl(GlesDirectLimits l, FramebufferFetch f, Target t) : limits(l), fetch(f), target(std::move(t)) {
        if (!target.format) throw std::invalid_argument("direct renderer requires an EFB format callback");
        run_gl(
            [this] {
                GLint alignment = 0;
                glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &alignment);
                if (alignment > 0) uniforms.align(std::size_t(alignment));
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
                    copies.destroy();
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
        auto& last = records.back();
        const auto index = static_cast<std::uint32_t>(records.size() - 1);
        const bool grouped = instance_group.open && instance_group.record == index;
        // Games rewrite unchanged state between draws, so plans are compared by content.
        if (!last.resident || !(last.program == &p || (grouped && last.program == p.instanced)) ||
            !states.same(last.state, last_state.index) || last.textures != last_textures.textures ||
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
        if (!grouped && last.instances) return false;
        // The same program and latches pack the same rows, but the texgen rows can differ.
        if (!uniforms.same_rows(grouped ? instance_group.base : last.blocks.matrices, normal ? 6 : 3)) return false;
        if (!grouped) {
            Program* variant = programs.instanced(p, state, draw, latch.components());
            if (!variant) return false;
            instance_group = {true, index, last.blocks.matrices, pn};
            last.program = variant;
            last.instance_offset = uniforms.begin_instances(last.blocks.matrices, normal);
            last.instances = 1;
        }
        uniforms.add_instance(normal);
        ++last.instances;
        ++stats.draws;
        ++stats.instanced_draws;
        return true;
    }
    std::optional<GlesInternalPrograms::Sources> internal_sources(const std::vector<std::uint32_t>& words) const {
        if (auto sources = CopyTextures::sources(words)) return sources;
        return target.internal_sources ? target.internal_sources(words) : std::nullopt;
    }
    void evicted(std::unique_ptr<Program> program) {
        const auto* p = program.get();
        if (batch.program == p) batch.valid = false;
        states.forget(p);
        // Its address may come back.
        if (last_uniform.program == p) last_uniform.valid = false;
        uniforms.forget(p);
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
        if (const auto name = copies.find(state, d, key.levels, memory, key.palette_hash)) return name;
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
        const auto name = copies.composed() ? copies.compose(entry->name, entry->content, d) : entry->name;
        evict_textures();
        return name;
    }
    void invalidate(const std::uint8_t* begin, std::size_t size) {
        for (auto& t : textures)
            if (!t->pointer || (t->pointer < begin + size && begin < t->pointer + t->source_bytes)) {
                t->validated = 0;
                t->generation = 0;
            }
        textures_changed();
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
        const auto& first = states.view(records[0].state).raster;
        if (first.scissor.width > EfbLayout::width / 2) return {};
        const StripTile tile{first.scissor, first.depth_test && first.depth_write};
        for (const auto& r : records) {
            const auto& raster = states.view(r.state).raster;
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
        const auto status = states.plan(state, *p, cmpr, planned_index, expanded);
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
            const auto planned = states.view(planned_index);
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
        uniforms.pack(state, p->plan->transform, true, latches);
        const UniformBlocks blocks{uniforms.matrices(), uniforms.shared(state, *p, latch.vectors(), 0),
                                   uniforms.post(state, *p)};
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
                              one_fog(state, states.view(planned_index).raster, eye_bounds[5], eye_bounds[2]);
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
                                                       batched.stride, states.view(batch.state).raster_state);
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
        if (draw.layout.normal.mode != AttributeMode::none) latch.capture(state, draw, memory);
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
        auto& p = programs.find(state, draw, latch.components());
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
            const auto status = states.plan(state, p, cmpr, planned_index);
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
        if (p.plan->transform.latched_normal) latch.resolve();
        const std::uint64_t latch_used = p.plan->transform.latched_normal ? latch.revision() + 1 : 0;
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
            if (full) uniforms.pack_all(state);
            else uniforms.pack(state, p.plan->transform, false, latches);
            blocks.shared = uniforms.shared(state, p, latch.vectors(), latch_used);
            blocks.post = uniforms.post(state, p);
        }
        const auto planned = states.view(last_state.index);
        if (limits.verify_textures || !(last_textures.valid && last_textures.bp == state.bp_revision() &&
                                        last_textures.segment == clock.segment && last_textures.frame == clock.frame &&
                                        last_textures.program == &p)) {
            last_textures.textures.fill(0);
            last_textures.samplers.fill(0);
            for (unsigned map = 0; map < 8; ++map)
                if (p.plan->maps & (1u << map)) {
                    last_textures.textures[map] = texture(state, map, planned.textures[map], memory, cmpr);
                    last_textures.samplers[map] = sampler(planned.textures[map].sampler);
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
            blocks.matrices = uniforms.matrices();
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
                        states.view(last.state).raster.alpha_factors != 2) {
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
        states.hand_over(seg);
        seg.runs.swap(runs);
        seg.mark_changes(clock.segment);
        seg.dynamic_vertices.swap(streams.dynamic_vertices());
        seg.vertices.swap(vertices);
        uniforms.hand_over(seg);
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
        geometries.release_retired();
        ++clock.segment;
        first_covers = false;
        geometries.evict();
        last_state.valid = last_uniform.valid = false;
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
std::uint64_t GlesDirect::strip_states() const { return impl_->states.strip_states(); }
void GlesDirect::next_frame() {
    ++impl_->clock.frame;
    impl_->textures_changed();
    impl_->geometries.pack();
    impl_->copies.next_frame();
}
void GlesDirect::invalidate(const void* data, std::size_t size) {
    impl_->invalidate(static_cast<const std::uint8_t*>(data), size);
}
GlesDirect::ResidentTarget GlesDirect::resident_copy(const TextureCopy& p, std::uint32_t token,
                                                     std::uint8_t* destination, std::size_t capacity,
                                                     std::uint64_t write_back, bool landed) {
    return impl_->copies.add(p, token, destination, capacity, write_back, landed);
}
bool GlesDirect::holds_copy(const TextureCopy& p, std::uint32_t token, const std::uint8_t* destination,
                            const std::uint8_t* contents) const {
    return impl_->copies.holds(p, token, destination, contents);
}
bool GlesDirect::land_write_back(std::uint32_t token, std::uint64_t write_back, std::vector<std::uint8_t> texels,
                                 bool encoded) {
    return impl_->copies.land(token, write_back, std::move(texels), encoded);
}
void GlesDirect::release(std::uint32_t token, std::size_t bytes) { impl_->copies.release(token, bytes); }
void GlesDirect::before_read(const void* data, std::size_t size) {
    impl_->copies.before_read(reinterpret_cast<std::uintptr_t>(data), size);
}
void GlesDirect::before_write(const void* data, std::size_t size) {
    impl_->copies.before_write(reinterpret_cast<std::uintptr_t>(data), size);
}
bool GlesDirect::resident_in(const void* data, std::size_t size) const {
    return impl_->copies.overlap(reinterpret_cast<std::uintptr_t>(data), size);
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
