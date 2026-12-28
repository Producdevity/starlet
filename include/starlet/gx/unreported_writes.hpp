#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace starlet::gx {

// What found the write: the stamps of a texture copy, or a periodic comparison of a vertex list, a vertex array or a
// texture.
enum class WriteCheck : std::uint8_t { copy, list, array, texture };

// CPU writes that changed data in use although no report covered them. Reports do not reach texture copies, so copy
// counts every overwritten one.
class UnreportedWrites {
public:
    // Later ranges count only in total().
    static constexpr std::size_t max_ranges = 512;
    struct Range {
        WriteCheck check;
        std::uint64_t address;
        std::size_t bytes;
        std::uint64_t count;
    };

    // The address is the game's, for lists the host pointer.
    void note(WriteCheck check, std::uint64_t address, std::size_t bytes) {
        ++totals_[std::size_t(check)];
        const Key key{{check, address}, bytes};
        const auto found = ranges_.find(key);
        if (found != ranges_.end()) ++found->second;
        else if (ranges_.size() < max_ranges) ranges_.emplace(key, 1);
    }
    std::uint64_t total(WriteCheck check) const { return totals_[std::size_t(check)]; }
    // The ranges with the most writes, most first.
    std::vector<Range> top(std::size_t limit) const {
        std::vector<Range> result;
        for (const auto& r : ranges_)
            result.push_back({r.first.first.first, r.first.first.second, r.first.second, r.second});
        std::stable_sort(result.begin(), result.end(),
                         [](const Range& a, const Range& b) { return a.count > b.count; });
        if (result.size() > limit) result.resize(limit);
        return result;
    }
    // Totals, then top(limit). game_address converts a list's pointer.
    std::string describe(std::size_t limit, std::uint32_t (*game_address)(const void*) = nullptr) const {
        static constexpr const char* names[] = {"copy", "list", "array", "texture"};
        std::string text;
        char part[96];
        for (std::size_t i = 0; i < totals_.size(); ++i) {
            std::snprintf(part, sizeof part, "%s%s %llu", i ? " " : "", names[i],
                          static_cast<unsigned long long>(totals_[i]));
            text += part;
        }
        for (const auto& r : top(limit)) {
            auto address = r.address;
            if (r.check == WriteCheck::list && game_address)
                address = game_address(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(address)));
            std::snprintf(part, sizeof part, ", %s 0x%08llx+%zu x%llu", names[std::size_t(r.check)],
                          static_cast<unsigned long long>(address), r.bytes, static_cast<unsigned long long>(r.count));
            text += part;
        }
        return text;
    }

private:
    using Key = std::pair<std::pair<WriteCheck, std::uint64_t>, std::size_t>;
    std::array<std::uint64_t, 4> totals_{};
    std::map<Key, std::uint64_t> ranges_;
};

} // namespace starlet::gx
