#pragma once

namespace starlet::gx_fifo {

// What a retrace shows.
struct VideoFrame {
    void* frame_buffer;
    bool black;
    unsigned width, height;
    unsigned retrace;
};

// Called on the guest CPU at each retrace, after the frame buffer registers latch; it must not block.
// Ports using this module's GPU pass present (gpu.hpp).
using VideoPresenter = void (*)(const VideoFrame&);
void set_video_presenter(VideoPresenter presenter);

}
