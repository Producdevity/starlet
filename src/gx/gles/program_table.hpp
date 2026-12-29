#pragma once

#include "program.hpp"
#include "recording_clock.hpp"
#include "starlet/gx/direct.hpp"
#include "starlet/gx/gles/direct.hpp"

#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace starlet::gx::gl {

// Recording thread. The programs that draws ask for, linked before their first draw. latch: the latched normal's
// components, 0, 3 or 9.
class ProgramTable {
public:
    using Evict = std::function<void(std::unique_ptr<Program>)>;
    // evict takes programs of earlier segments, whose draws may still be queued.
    ProgramTable(const GlesDirectLimits& limits, FramebufferFetch fetch, const RecordingClock& clock,
                 GlesDirectStats& stats, Evict evict)
        : limits_(limits), fetch_(fetch), clock_(clock), stats_(stats), evict_(std::move(evict)) {}
    Program& find(const State& state, const Draw& draw, std::uint8_t latch) {
        if (!(last_registers_.valid && last_registers_.bp == state.bp_revision()))
            last_registers_ = {true, state.bp_revision(), direct_program_register_word(state, limits_.shading)};
        const auto registers = last_registers_.word;
        if (last_program_.valid && last_program_.bp == state.bp_state_revision() &&
            last_program_.cp == state.cp_layout_revision() && last_program_.xf == state.xf_register_revision() &&
            last_program_.vat == draw.vat && last_program_.registers == registers && last_program_.latch == latch) {
            ++stats_.program_hits;
            use(*last_program_.program);
            return *last_program_.program;
        }
        return look_up(state, draw, latch, registers);
    }
    // Null when the state cannot be batched or instanced; the program is then no longer marked for it.
    Program* batched(Program& base, const State& state, const Draw& draw) {
        if (!base.batched && !plan_batched(base, state, draw)) return nullptr;
        use(*base.batched);
        return base.batched;
    }
    Program* instanced(Program& base, const State& state, const Draw& draw, std::uint8_t latch) {
        if (!base.instanced && !plan_instanced(base, state, draw, latch)) return nullptr;
        use(*base.instanced);
        return base.instanced;
    }
    // The batched program p with options.
    Program& variant(Program& p, const State& state, const Draw& draw, std::uint32_t options) {
        if (!options) return p;
        auto& found = p.variants[options];
        if (!found) found = plan_variant(p, state, draw, options);
        use(*found);
        return *found;
    }
    void evict() { evict_except(nullptr); }
    std::size_t size() const { return programs_.size(); }
    // GL thread, once recording has ended.
    void destroy();

private:
    struct Words {
        std::vector<std::uint32_t> words;
        Program* program;
    };
    void use(Program& p) {
        p.used = ++sequence_;
        p.segment = clock_.segment;
    }
    Program& look_up(const State& state, const Draw& draw, std::uint8_t latch, std::uint32_t registers);
    Program& plan(const State& state, const Draw& draw, std::uint8_t latch, std::uint64_t hash);
    bool plan_batched(Program& base, const State& state, const Draw& draw);
    bool plan_instanced(Program& base, const State& state, const Draw& draw, std::uint8_t latch);
    Program* plan_variant(Program& p, const State& state, const Draw& draw, std::uint32_t options);
    template <class Match> Program* find_words(std::uint64_t hash, Match matches) const;
    template <class Plan> Program* derived(const Program& base, std::uint32_t word, Plan plan);
    Program& create(std::uint64_t hash, std::shared_ptr<const DirectProgram> plan);
    void evict_except(const Program* keep);
    const GlesDirectLimits& limits_;
    FramebufferFetch fetch_;
    const RecordingClock& clock_;
    GlesDirectStats& stats_;
    Evict evict_;
    std::vector<std::unique_ptr<Program>> programs_;
    std::unordered_multimap<std::uint64_t, Words> index_;
    std::vector<std::uint32_t> words_; // Of the program being looked up.
    std::uint64_t sequence_ = 0;
    // bp ignores TEV colour writes and cp array bindings, which change between most draws.
    struct {
        bool valid = false;
        std::uint64_t bp = 0, cp = 0, xf = 0;
        std::uint32_t registers = 0;
        std::uint8_t vat = 0;
        Program* program = nullptr;
        std::uint8_t latch = 0;
    } last_program_;
    struct {
        bool valid = false;
        std::uint64_t bp = 0;
        std::uint32_t word = 0;
    } last_registers_;
};

// In the header because draws call them.
template <class Match> Program* ProgramTable::find_words(std::uint64_t hash, Match matches) const {
    const auto range = index_.equal_range(hash);
    for (auto it = range.first; it != range.second; ++it)
        if (matches(it->second.words)) return it->second.program;
    return nullptr;
}

inline Program& ProgramTable::look_up(const State& state, const Draw& draw, std::uint8_t latch,
                                      std::uint32_t registers) {
    const auto key = direct_program_key(state, draw.layout, fetch_, limits_.shading, latch);
    const auto hash = key.hash;
    Program* found = find_words(hash, [&](const auto& other) { return key.matches(state, other); });
    if (!found) {
        found = &plan(state, draw, latch, hash);
    } else ++stats_.program_hits;
    use(*found);
    last_program_ = {true,
                     state.bp_state_revision(),
                     state.cp_layout_revision(),
                     state.xf_register_revision(),
                     registers,
                     draw.vat,
                     found,
                     latch};
    return *found;
}
}
