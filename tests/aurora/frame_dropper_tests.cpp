#include "frame_dropper.hpp"

#include <iostream>
#include <stdexcept>

using aurora::starlet_backend::FrameDropper;

namespace {
void check(bool value, const char* what) {
    if (!value) throw std::runtime_error(what);
}

char shadow[1], picture[1];

void copy(FrameDropper& d, const void* to, unsigned width = 64, unsigned format = 5, bool mips = false) {
    d.copy_format(width, 64, format, mips);
    d.copy(to);
}

void draw_frame_with_shadow(FrameDropper& d) {
    copy(d, shadow);
    d.commands_complete();
    check(!d.drain(true, false), "a frame that is not skipped is drawn");
    d.end_frame();
}

bool drops(FrameDropper& d) {
    d.commands_complete();
    const bool dropped = d.drain(true, true);
    d.end_frame();
    return dropped;
}

void drops_a_frame_that_repeats_its_copies() {
    FrameDropper d;
    draw_frame_with_shadow(d);
    copy(d, shadow);
    check(drops(d), "the same copy again");
    copy(d, shadow);
    check(drops(d), "a dropped frame leaves the drawn copies as they are");
    check(drops(d), "no copy at all");
    copy(d, shadow);
    copy(d, picture);
    check(!drops(d), "one copy is new");
    check(d.lost_copies() == 0, "nothing lost");
}

void draws_a_frame_that_copies_after_a_drain() {
    FrameDropper d;
    draw_frame_with_shadow(d);
    check(!d.drain(true, true), "more commands may follow the first drain");
    copy(d, picture);
    d.commands_complete();
    check(!d.drain(false, true), "the whole frame is drawn");
    d.end_frame();
    check(d.lost_copies() == 0, "the picture is not lost");
    copy(d, picture);
    check(drops(d), "the skipped frame was drawn, so its copy counts");
}

void a_new_size_or_format_is_a_new_copy() {
    FrameDropper d;
    draw_frame_with_shadow(d);
    copy(d, shadow, 320);
    check(!drops(d), "size");
    draw_frame_with_shadow(d);
    copy(d, shadow, 64, 6);
    check(!drops(d), "format");
    draw_frame_with_shadow(d);
    copy(d, shadow, 64, 5, true);
    check(!drops(d), "mipmaps");
}

void a_destroyed_copy_is_made_again() {
    FrameDropper d;
    draw_frame_with_shadow(d);
    d.destroy_copy(picture);
    d.destroy_copy(shadow);
    copy(d, shadow);
    check(!drops(d), "the drawn copy is gone");
}

void counts_copies_after_the_last_drain() {
    FrameDropper d;
    draw_frame_with_shadow(d);
    d.commands_complete();
    check(d.drain(true, true), "nothing new so far");
    copy(d, shadow);
    check(d.lost_copies() == 0, "a repeated copy is not lost");
    copy(d, picture);
    check(d.drain(false, true), "the decision holds for the whole frame");
    d.end_frame();
    check(d.lost_copies() == 1, "a new one is");
    check(!d.drain(true, true), "each frame says when its commands are complete");
}
} // namespace

int main() {
    try {
        drops_a_frame_that_repeats_its_copies();
        draws_a_frame_that_copies_after_a_drain();
        a_new_size_or_format_is_a_new_copy();
        a_destroyed_copy_is_made_again();
        counts_copies_after_the_last_drain();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
