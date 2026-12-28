#pragma once

namespace starlet::gx_fifo {

struct VideoFrame {
    void* frame_buffer;
    bool black;
    unsigned width, height;
    unsigned retrace;
};

// Called on the guest CPU at each retrace. It must not block.
using VideoPresenter = void (*)(const VideoFrame&);
void set_video_presenter(VideoPresenter presenter);

}
