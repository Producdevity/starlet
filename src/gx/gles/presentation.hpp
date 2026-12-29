#pragma once

#include "gl_util.hpp"

#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>

namespace starlet::gx::gl {

// Draws the window and swaps, on a thread with a context of its own.
class Presentation {
public:
    struct Frame {
        GLuint texture = 0;
        GLsync written = nullptr;
        bool rgb = false;
        int source_width = 0, source_height = 0, left = 0, bottom = 0, width = 0, height = 0;
    };
    // draw: draws the bound texture into the window.
    Presentation(RenderPass& pass, const std::function<void()>& swap, std::function<void(const Frame&)> draw)
        : pass_(pass), swap_(swap), draw_(std::move(draw)) {}
    // Owner thread.
    void start(std::function<void()> bind, std::function<void()> unbind);
    void stop();
    bool running() const { return running_; }

    // GL thread. Hands the frame over once the previous one is swapped.
    void show(Frame frame);
    // Before writing or deleting a texture the presentation thread may still read.
    void release(GLuint texture);

private:
    void run();
    // Returns once the last frame handed over is swapped.
    std::unique_lock<std::mutex> finished_frame();
    RenderPass& pass_;
    const std::function<void()>& swap_;
    const std::function<void(const Frame&)> draw_;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable changed_;
    Frame frame_;
    bool running_ = false, stopping_ = false, busy_ = false;
    GLuint shown_ = 0;
    GLsync read_ = nullptr; // Signals once the GPU has read the shown texture.
    std::exception_ptr failure_;
};
}
