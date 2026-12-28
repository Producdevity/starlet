#pragma once

#include <cstdint>
#include <set>
#include <tuple>
#include <utility>

namespace aurora::starlet_backend {

// Drops a skipped frame's draws and EFB copies if the last drawn frame made all of its copies too: later frames then
// sample copies that are one frame older.
class FrameDropper {
public:
    void copy_format(std::uint32_t width, std::uint32_t height, std::uint32_t format, bool mips) {
        width_ = width;
        height_ = height;
        format_ = format;
        mips_ = mips;
    }
    void copy(const void* destination) {
        const Copy copy{destination, width_, height_, format_, mips_};
        lost_copies_ += dropping_ && drawn_.count(copy) == 0;
        frame_.insert(copy);
    }
    void destroy_copy(const void* destination) {
        for (auto at = drawn_.lower_bound({destination, 0, 0, 0, false});
             at != drawn_.end() && std::get<0>(*at) == destination;) {
            at = drawn_.erase(at);
        }
    }
    // The next drain is the frame's last one with draws or copies.
    void commands_complete() { complete_ = true; }

    // At each drain: whether to drop its draws. A frame that drained before its commands were complete is not dropped.
    bool drain(bool begins_frame, bool skipped) {
        if (begins_frame) {
            dropping_ = skipped && complete_ && copies_drawn();
        }
        return dropping_;
    }
    void end_frame() {
        if (!std::exchange(dropping_, false)) {
            drawn_.swap(frame_);
        }
        frame_.clear();
        complete_ = false;
    }

    // Dropped although no drawn frame had made them: must stay 0.
    std::uint64_t lost_copies() const { return lost_copies_; }

private:
    using Copy = std::tuple<const void*, std::uint32_t, std::uint32_t, std::uint32_t, bool>;
    bool copies_drawn() const {
        for (const auto& copy : frame_) {
            if (drawn_.count(copy) == 0) {
                return false;
            }
        }
        return true;
    }

    std::set<Copy> frame_, drawn_;
    std::uint32_t width_ = 0, height_ = 0, format_ = 0;
    bool mips_ = false, complete_ = false, dropping_ = false;
    std::uint64_t lost_copies_ = 0;
};

} // namespace aurora::starlet_backend
