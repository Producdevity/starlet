#include "state_planner.hpp"

namespace starlet::gx::gl {

template <class Result, std::size_t N, std::size_t Entries, class Build>
DrawStatus StatePlanner::group_plan(std::array<GroupPlan<Result, N>, Entries>& cache, TextureCmprModel cmpr,
                                    const std::array<std::uint32_t, N>& words, std::shared_ptr<const Result>& out,
                                    Build build, std::uint64_t& hits, std::uint64_t& id) {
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
        id = entry.id = next_state_group_++;
    }
    return status;
}

DrawStatus StatePlanner::grouped_state(const State& state, const Program& program, TextureCmprModel cmpr,
                                       StatePlan& out) {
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
        raster_plans_, TextureCmprModel{}, raster, out.raster,
        [&](auto& result) {
            return plan_direct_raster(state, *program.plan, result, limits_.guard_band, limits_.fractional_viewport);
        },
        stats_.raster_plan_hits, out.groups.raster);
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
    out.groups.tev = next_state_group_++;
    return group_plan(
        texture_plans_, cmpr, textures, out.textures,
        [&](auto& result) { return plan_direct_textures(state, *program.plan, cmpr, result); },
        stats_.texture_plan_hits, out.groups.textures);
}

void StatePlanner::forget(const Program* program) {
    for (auto& ways : state_plans_)
        for (auto& cached : ways)
            if (cached.program == program) cached.program = nullptr;
}
}
