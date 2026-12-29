#include "program_table.hpp"
#include "hash.hpp"

#include <algorithm>
#include <stdexcept>

namespace starlet::gx::gl {
namespace {
// Whether TEV registers of zero can fail the alpha test for every texel. Draws of other programs are not checked.
bool rejectable(const DirectProgram& p) {
    TevUniforms zero;
    zero.alpha_reference = {254, 254};
    return p.fast && alpha_test_always_fails(p.tev, zero);
}

// Batched positions are in eye space, so the program may read no object-space input.
bool batchable(const DirectProgram& p) {
    return p.fast && !p.transform.latched_normal && !transform_reads_object_space(p.transform);
}

// Emboss texgens read the normal matrix outside the instanced rows; see generate_transform_glsl.
bool instanceable(const DirectProgram& p) {
    if (!p.fast || p.batched) return false;
    for (unsigned i = 0; i < p.transform.texgen_count; ++i)
        if (p.transform.texgens[i].type == 1) return false;
    return true;
}
}

// The program of base's words followed by word; plan runs when it does not exist yet. Null when plan fails.
template <class Plan> Program* ProgramTable::derived(const Program& base, std::uint32_t word, Plan plan) {
    words_ = base.words;
    words_.push_back(word);
    const auto hash = hash_words(words_);
    if (auto* found = find_words(hash, [&](const auto& other) { return other == words_; })) return found;
    auto planned = plan();
    return planned ? &create(hash, std::move(planned.program)) : nullptr;
}

Program& ProgramTable::plan(const State& state, const Draw& draw, std::uint8_t latch, std::uint64_t hash) {
    direct_program_words(state, draw.layout, fetch_, limits_.shading, words_, latch);
    auto planned = plan_direct_program(state, draw.layout, fetch_, limits_.shading, false, latch);
    if (!planned) throw std::runtime_error(planned.status.message);
    auto& p = create(hash, std::move(planned.program));
    p.batchable = batchable(*p.plan);
    p.instanceable = instanceable(*p.plan);
    p.rejectable = rejectable(*p.plan);
    return p;
}

bool ProgramTable::plan_batched(Program& base, const State& state, const Draw& draw) {
    base.batched = derived(base, batched_program_word,
                           [&] { return plan_direct_program(state, draw.layout, fetch_, limits_.shading, true); });
    if (!base.batched) base.batchable = false;
    return base.batched;
}

bool ProgramTable::plan_instanced(Program& base, const State& state, const Draw& draw, std::uint8_t latch) {
    base.instanced = derived(base, instanced_program_word, [&] {
        return plan_direct_program(state, draw.layout, fetch_, limits_.shading, false, latch, true);
    });
    if (!base.instanced) base.instanceable = false;
    return base.instanced;
}

Program* ProgramTable::plan_variant(Program& p, const State& state, const Draw& draw, std::uint32_t options) {
    return derived(p, options, [&] {
        auto planned = plan_direct_program(state, draw.layout, fetch_, limits_.shading, true, 0, false, options);
        if (!planned) throw std::runtime_error(planned.status.message);
        return planned;
    });
}

// Words that differ only in registers the program ignores share one program.
Program& ProgramTable::create(std::uint64_t hash, std::shared_ptr<const DirectProgram> plan) {
    ++stats_.program_misses;
    const auto source_hash =
        hash_bytes(reinterpret_cast<const std::uint8_t*>(plan->vertex.data()), plan->vertex.size()) ^
        hash_bytes(reinterpret_cast<const std::uint8_t*>(plan->fragment.data()), plan->fragment.size());
    const auto same = std::find_if(programs_.begin(), programs_.end(), [&](const auto& p) {
        return p->source_hash == source_hash && same_direct_program(*p->plan, *plan);
    });
    Program* found = same == programs_.end() ? nullptr : same->get();
    if (!found) {
        auto entry = std::make_unique<Program>();
        entry->words = words_;
        entry->source_hash = source_hash;
        entry->plan = std::move(plan);
        found = entry.get();
        programs_.push_back(std::move(entry));
    }
    if (index_.size() >= limits_.programs * 16)
        for (auto it = index_.begin(); it != index_.end();)
            it = it->second.words == it->second.program->words ? std::next(it) : index_.erase(it);
    index_.emplace(hash, Words{words_, found});
    use(*found);
    evict_except(found);
    return *found;
}

void ProgramTable::evict_except(const Program* keep) {
    while (programs_.size() > limits_.programs) {
        auto oldest = programs_.end();
        for (auto it = programs_.begin(); it != programs_.end(); ++it)
            if (it->get() != keep && (*it)->segment != clock_.segment &&
                (oldest == programs_.end() || (*it)->used < (*oldest)->used))
                oldest = it;
        if (oldest == programs_.end()) return;
        for (auto it = index_.begin(); it != index_.end();)
            it = it->second.program == oldest->get() ? index_.erase(it) : std::next(it);
        for (auto& other : programs_) {
            if (other->batched == oldest->get()) other->batched = nullptr;
            for (auto& variant : other->variants)
                if (variant == oldest->get()) variant = nullptr;
            if (other->instanced == oldest->get()) other->instanced = nullptr;
        }
        evict_(std::move(*oldest));
        programs_.erase(oldest);
        last_program_.valid = false;
    }
}

void ProgramTable::destroy() {
    for (const auto& p : programs_)
        if (p->linked.name) glDeleteProgram(p->linked.name);
}
}
