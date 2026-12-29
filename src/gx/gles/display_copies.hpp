#pragma once

#include "efb_shape.hpp"
#include "efb_surfaces.hpp"
#include "pass_context.hpp"
#include "presentation.hpp"
#include "starlet/gx/display_copy.hpp"

#include <cstdint>
#include <deque>
#include <optional>
#include <utility>
#include <vector>

namespace starlet::gx::gl {

// Copies the EFB to XFBs and draws those into the window. GL thread, but for draw.
class DisplayCopies {
public:
    DisplayCopies(const EfbShape& efb, EfbSurfaces& surfaces, PassContext& passes, Presentation& presentation)
        : efb_(efb), surfaces_(surfaces), passes_(passes), presentation_(presentation) {}
    // resident: into a texture for bind, else as YUYV into destination. rgb: resident copies skip the YUYV encode.
    void copy(const DisplayCopy& p, std::uint8_t* destination, bool resident, bool rgb);
    // Binds the resident copy of f, or else f's own bytes, and describes it in shown.
    void bind(const FramebufferView& f, bool rgb, Presentation::Frame& shown);
    // The bound texture into the bound framebuffer. On either thread that presents.
    void draw(const Presentation::Frame& f) const;
    void destroy();

private:
    struct Xfb {
        const std::uint8_t* data;
        GLuint texture;
        int width, height;
        GLuint framebuffer = 0;
    };
    void create_programs(bool copy);
    void create_rgb_programs();
    const EfbShape& efb_;
    EfbSurfaces& surfaces_;
    PassContext& passes_;
    Presentation& presentation_;
    std::vector<Xfb> xfbs_;
    GLuint copy_program_ = 0, present_program_ = 0;
    GLint copy_geometry_ = -1, copy_filter_ = -1, present_source_ = -1, present_destination_ = -1;
    GLuint rgb_copy_program_ = 0, rgb_present_program_ = 0, rgb_taps_program_ = 0;
    GLint rgb_copy_geometry_ = -1, rgb_copy_filter_ = -1, rgb_taps_ = -1;
};

// Recognizes a presentation that would repeat the previous one. Owner thread.
class PresentationHistory {
public:
    void copied(const std::uint8_t* destination);
    // Records the presentation unless it repeats. data: null for black.
    bool repeats(const std::uint8_t* data, int width, int height, bool black);

private:
    struct Presented {
        const std::uint8_t* data;
        std::uint64_t copies;
        int width, height;
        bool black;
        bool operator==(const Presented& o) const {
            return data == o.data && copies == o.copies && width == o.width && height == o.height && black == o.black;
        }
    };
    std::uint64_t serial(const std::uint8_t* data) const;
    std::optional<Presented> last_;
    // The latest copy into each recent destination.
    std::uint64_t copies_ = 0;
    std::deque<std::pair<const std::uint8_t*, std::uint64_t>> serials_;
};
}
