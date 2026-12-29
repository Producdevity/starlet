#include "starlet/gx/gles/direct.hpp"

#include <algorithm>
#include <cstring>

namespace starlet::gx {
namespace {
std::uint64_t stamp_word(std::uint64_t stamp, std::size_t block) { return stamp * 0x9e3779b97f4a7c15ull + block; }
// Sampled, because stamping costs a cache miss per block and a game that reuses the memory overwrites far more.
template <class F> bool sampled_blocks(std::size_t blocks, F f) {
    const std::size_t step = std::max<std::size_t>(1, blocks / 63);
    for (std::size_t block = 0; block < blocks; block += step)
        if (!f(block)) return false;
    return !blocks || f(blocks - 1);
}
// With a wider stride, the blocks between the tile rows are not the copy's.
template <class F> bool stamp_blocks(const GlesResidentCopy& c, F f) {
    if (!c.rows.count || c.rows.bytes >= c.rows.stride) return sampled_blocks(c.bytes / 32, f);
    const auto per_row = c.rows.bytes / 32, stride = c.rows.stride / 32;
    return sampled_blocks(c.rows.count * per_row, [&](std::size_t i) { return f(i / per_row * stride + i % per_row); });
}
}
void GlesResidentCopy::write_stamps() const {
    stamp_blocks(*this, [this](std::size_t block) {
        const auto word = stamp_word(stamp, block);
        std::memcpy(destination + block * 32, &word, sizeof word);
        return true;
    });
}
bool GlesResidentCopy::stamped(std::size_t block) const {
    const auto word = stamp_word(stamp, block);
    return std::memcmp(destination + block * 32, &word, sizeof word) == 0;
}
bool GlesResidentCopy::intact() const {
    if (expected)
        return each_owned([this](std::size_t from, std::size_t to) {
            return std::memcmp(destination + from, expected->data() + from, to - from) == 0;
        });
    return !stamp || stamp_blocks(*this, [this](std::size_t block) {
        return covers(block * 32, block * 32 + 32) || stamped(block);
    });
}
bool GlesResidentCopy::covers(std::size_t begin, std::size_t end) const {
    for (const auto& r : covered)
        if (r.first <= begin && end <= r.second) return true;
    return false;
}
bool GlesResidentCopy::cover(std::size_t begin, std::size_t end) {
    auto it = covered.begin();
    while (it != covered.end() && it->second < begin) ++it;
    while (it != covered.end() && it->first <= end) {
        begin = std::min(begin, it->first);
        end = std::max(end, it->second);
        it = covered.erase(it);
    }
    covered.insert(it, {begin, end});
    return each_owned([](std::size_t, std::size_t) { return false; });
}
void GlesResidentCopy::store(const std::vector<std::uint8_t>& pixels) const {
    std::vector<std::uint8_t> kept;
    for (const auto& r : covered) kept.insert(kept.end(), destination + r.first, destination + r.second);
    store_texture_copy(plan, {pixels.data(), pixels.size()}, destination, capacity);
    auto from = kept.data();
    for (const auto& r : covered) {
        std::memcpy(destination + r.first, from, r.second - r.first);
        from += r.second - r.first;
    }
}
bool GlesResidentCopy::owns(std::size_t begin, std::size_t end) const {
    return !each_owned([begin, end](std::size_t from, std::size_t to) { return !(from < end && begin < to); });
}
}
