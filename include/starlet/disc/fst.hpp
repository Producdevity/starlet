#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace starlet::disc {

struct FstEntry {
    std::string name;
    std::uint32_t parent = 0;  // index of the containing directory
    std::uint32_t next = 0;    // first index after this entry and everything inside it
    std::uint32_t length = 0;
    std::uint64_t offset = 0;  // in the game volume, in bytes
    bool directory = false;
};

// sys/fst.bin. Rejects sibling names that differ only in case, because a FAT card cannot hold both.
class FileTable {
public:
    FileTable(const std::uint8_t* data, std::size_t size, unsigned shift);
    FileTable(const std::vector<std::uint8_t>& fst, unsigned shift) : FileTable(fst.data(), fst.size(), shift) {}

    std::uint32_t size() const noexcept { return static_cast<std::uint32_t>(entries_.size()); }
    const FstEntry& entry(std::uint32_t index) const;
    std::string path(std::uint32_t index) const;
    // From host_name() components.
    std::string host_path(std::uint32_t index) const;
    // The DVD SDK's lookup: ignores ASCII case; a '/' at the start of any component returns to the root.
    std::optional<std::uint32_t> resolve(std::string_view path, std::uint32_t cwd = 0) const;

private:
    std::vector<FstEntry> entries_;
};

// A name that is valid on FAT, exFAT and APFS and maps back uniquely: other bytes become %XX.
std::string host_name(std::string_view fst_name);

} // namespace starlet::disc
