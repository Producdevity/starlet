#pragma once

#include "recording_clock.hpp"
#include "segment.hpp"
#include "starlet/gx/direct.hpp"
#include "starlet/gx/gles/direct.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace starlet::gx::gl {

// Recording thread. The raster, texture and TEV state of the draws. State that did not change is planned once.
class StatePlanner {
public:
    StatePlanner(const GlesDirectLimits& limits, const RecordingClock& clock, GlesDirectStats& stats)
        : limits_(limits), clock_(clock), stats_(stats) {}
    // index: of the state in the segment.
    DrawStatus plan(const State& state, const Program& program, TextureCmprModel cmpr, std::uint32_t& index,
                    bool expanded = false) {
        const auto& registers = state.draw_registers();
        const bool indirect = program.plan->indirect.lookup_mask;
        const auto hash = registers.hash(true, indirect);
        auto& ways = state_plans_[(hash ^ (reinterpret_cast<std::uintptr_t>(&program) >> 4)) % state_plans_.size()];
        const auto holds = [&](const StatePlan& s) {
            return s.program == &program && s.hash == hash && s.cmpr == cmpr;
        };
        auto& cached = ways[holds(ways[0]) ? 0 : holds(ways[1]) ? 1 : ways[0].used > ways[1].used];
        cached.used = ++sequence_;
        if (holds(cached) && registers.matches(cached.registers, true, indirect)) {
            ++stats_.state_hits;
            const bool same_regular =
                !std::memcmp(registers.words.data() + 270, cached.registers.words.data() + 270, 32);
            if (cached.segment == clock_.segment && cached.expanded == expanded &&
                (program.plan->batched || same_regular)) {
                index = cached.index;
                ++stats_.state_reuses;
                return {};
            }
            if (!program.plan->batched && !same_regular) {
                cached.tev = capture_tev_uniforms(state);
                cached.groups.tev = next_state_group_++;
            }
            if (!same_regular) {
                std::copy_n(registers.words.data() + 270, 8, cached.registers.words.data() + 270);
                std::copy_n(registers.lanes.data() + 4, 4, cached.registers.lanes.data() + 4);
            }
        } else {
            ++stats_.state_misses;
            cached.program = nullptr;
            const auto status = grouped_state(state, program, cmpr, cached);
            if (!status) return status;
            cached.program = &program;
            cached.hash = hash;
            cached.cmpr = cmpr;
            cached.registers = registers;
        }
        index = static_cast<std::uint32_t>(states_.size());
        const auto raster = snapshot_raster(cached.groups.raster, *cached.raster, expanded);
        states_.push_back({raster, cached.textures.get(), cached.tev, cached.groups, expanded});
        strip_states_ += cached.raster->raster.strip || cached.raster->raster.split;
        stats_.state_snapshot_bytes += sizeof(DrawStateRecord);
        ++stats_.state_plans;
        cached.segment = clock_.segment;
        cached.index = index;
        cached.expanded = expanded;
        return {};
    }
    DrawStateView view(std::uint32_t index) const {
        const auto& entry = states_[index];
        return {raster_states_[entry.raster], *entry.textures, entry.tev};
    }
    bool same(std::uint32_t a, std::uint32_t b) const {
        if (a == b) return true;
        const auto& x = states_[a];
        const auto& y = states_[b];
        return x.expanded == y.expanded && x.tev == y.tev &&
               (x.raster == y.raster || x.groups.raster == y.groups.raster ||
                raster_states_[x.raster] == raster_states_[y.raster]) &&
               (x.textures == y.textures || *x.textures == *y.textures);
    }
    // Grows when a segment first uses a state that draws into the strip.
    std::uint64_t strip_states() const { return strip_states_; }
    void forget(const Program* program);
    void hand_over(Segment& segment) {
        segment.states.swap(states_);
        segment.raster_states.swap(raster_states_);
        segment.plans.swap(retired_plans_);
    }
    // Drops the states of draws that are not handed over.
    void clear() {
        states_.clear();
        raster_states_.clear();
    }

private:
    struct SnapshotSlot {
        std::uint64_t segment = 0, group = 0;
        std::uint32_t index = 0;
        bool expanded = false;
    };
    template <class Result, std::size_t N> struct GroupPlan {
        std::uint64_t hash = 0, id = 0;
        TextureCmprModel cmpr{};
        std::array<std::uint32_t, N> words{};
        std::shared_ptr<const Result> result;
    };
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
    template <class T> void replace_plan(std::shared_ptr<const T>& plan, std::shared_ptr<const T> next) {
        if (plan) retired_plans_.push_back(std::move(plan));
        plan = std::move(next);
    }
    std::uint32_t snapshot_raster(std::uint64_t id, const DirectRasterState& value, bool expanded) {
        auto& slot = raster_snapshots_[(id ^ (expanded ? (std::uint64_t{1} << 63) : 0)) % raster_snapshots_.size()];
        if (slot.segment == clock_.segment && slot.group == id && slot.expanded == expanded) return slot.index;
        const auto index = static_cast<std::uint32_t>(raster_states_.size());
        raster_states_.push_back(value);
        if (expanded) raster_states_.back().raster.cull = 0;
        ++stats_.raster_snapshots;
        stats_.state_snapshot_bytes += sizeof(DirectRasterState);
        slot = {clock_.segment, id, index, expanded};
        return index;
    }
    template <class Result, std::size_t N, std::size_t Entries, class Build>
    DrawStatus group_plan(std::array<GroupPlan<Result, N>, Entries>& cache, TextureCmprModel cmpr,
                          const std::array<std::uint32_t, N>& words, std::shared_ptr<const Result>& out, Build build,
                          std::uint64_t& hits, std::uint64_t& id);
    DrawStatus grouped_state(const State& state, const Program& program, TextureCmprModel cmpr, StatePlan& out);
    const GlesDirectLimits& limits_;
    const RecordingClock& clock_;
    GlesDirectStats& stats_;
    std::vector<DrawStateRecord> states_;
    std::vector<DirectRasterState> raster_states_;
    // Recorded draws may still point at these plans.
    std::vector<std::shared_ptr<const void>> retired_plans_;
    std::array<SnapshotSlot, 512> raster_snapshots_;
    std::array<GroupPlan<DirectRasterState, 32>, 256> raster_plans_;
    std::array<GroupPlan<DirectTextureState, 160>, 1024> texture_plans_;
    std::array<std::array<StatePlan, 2>, 2048> state_plans_;
    std::uint64_t next_state_group_ = 1, sequence_ = 0, strip_states_ = 0;
};
}
