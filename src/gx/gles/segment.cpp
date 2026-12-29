#include "segment.hpp"

#include <utility>

namespace starlet::gx::gl {
namespace {
std::uint16_t uniform_changes(const StateGroups& a, const StateGroups& b) {
    std::uint16_t changes = 0;
    if (a.tev != b.tev) changes |= tev_colors | alpha_reference | z_bias;
    if (a.raster != b.raster) changes |= constant_alpha | fog_parameters;
    if (a.textures != b.textures) changes |= coordinate_scales | indirect | lod_bias;
    return changes;
}
}

void Segment::mark_changes(std::uint64_t number) {
    const DrawStateRecord* previous = nullptr;
    std::array<GLuint, 8> textures{}, samplers{};
    std::uint8_t bound = 0;
    for (auto& record : records) {
        const auto& state = states[record.state];
        auto& program = *record.program;
        if (program.uniform_record_segment == number)
            record.uniform_changes = uniform_changes(states[program.uniform_record_state].groups, state.groups);
        program.uniform_record_segment = number;
        program.uniform_record_state = record.state;
        if (previous)
            record.raster_changed =
                previous->groups.raster != state.groups.raster || previous->expanded != state.expanded;
        previous = &state;
        record.texture_changes = 0;
        for (unsigned map = 0; map < 8; ++map)
            if (program.plan->maps & (1u << map)) {
                if (!(bound & (1u << map)) || textures[map] != record.textures[map] ||
                    samplers[map] != record.samplers[map])
                    record.texture_changes |= 1u << map;
                textures[map] = record.textures[map];
                samplers[map] = record.samplers[map];
                bound |= 1u << map;
            }
    }
}

void Segment::clear() {
    before.clear();
    after.clear();
    warm.clear();
    records.clear();
    states.clear();
    runs.clear();
    dynamic_vertices.clear();
    vertices.clear();
    uniforms.clear();
    indices.clear();
    raster_states.clear();
    plans.clear();
}

std::shared_ptr<Segment> SegmentPool::take() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!segments_.empty()) {
            auto segment = std::move(segments_.back());
            segments_.pop_back();
            return segment;
        }
    }
    return std::make_shared<Segment>();
}

void SegmentPool::give_back(std::shared_ptr<Segment> segment) {
    segment->clear();
    std::lock_guard<std::mutex> lock(mutex_);
    if (segments_.size() < 4) segments_.push_back(std::move(segment));
}
}
