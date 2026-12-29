#include "presentation.hpp"
#include "fence.hpp"
#include "starlet/gx/sync_stats.hpp"

#include <stdexcept>
#include <utility>

namespace starlet::gx::gl {

void Presentation::start(std::function<void()> bind, std::function<void()> unbind) {
    stopping_ = false;
    thread_ = std::thread([this, bind = std::move(bind), unbind = std::move(unbind)] {
        bind();
        run();
        unbind();
    });
    running_ = true;
}

void Presentation::stop() {
    if (!running_) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    changed_.notify_all();
    thread_.join();
    running_ = false;
}

void Presentation::show(Frame frame) {
    const auto lock = finished_frame();
    frame.written = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (!frame.written) throw std::runtime_error("GLES presentation fence allocation failed");
    glFlush();
    pass_.end();
    gl_check("presentation hand-over");
    frame_ = frame;
    shown_ = frame.texture;
    busy_ = true;
    changed_.notify_all();
}

void Presentation::release(GLuint texture) {
    if (!running_ || !texture) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shown_ != texture) return;
    }
    const auto lock = finished_frame();
    if (read_) {
        glWaitSync(read_, 0, GL_TIMEOUT_IGNORED);
        glDeleteSync(read_);
        read_ = nullptr;
    }
}

std::unique_lock<std::mutex> Presentation::finished_frame() {
    std::unique_lock<std::mutex> lock(mutex_);
    sync_stats::Wait blocked("presentation (previous frame)");
    changed_.wait(lock, [&] { return !busy_; });
    if (failure_) std::rethrow_exception(failure_);
    return lock;
}

void Presentation::run() {
    GLuint empty_vao = 0;
    GLsync previous = nullptr;
    for (;;) {
        Frame f;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            changed_.wait(lock, [&] { return busy_ || stopping_; });
            if (!busy_) break;
            f = frame_;
        }
        GLsync read = nullptr;
        std::exception_ptr failure;
        try {
            if (!empty_vao) glGenVertexArrays(1, &empty_vao);
            if (previous) {
                if (!retired(previous, GL_SYNC_FLUSH_COMMANDS_BIT, "previous frame"))
                    throw std::runtime_error("GLES previous frame did not retire");
                glDeleteSync(previous);
                previous = nullptr;
            }
            glWaitSync(f.written, 0, GL_TIMEOUT_IGNORED);
            glDeleteSync(f.written);
            fullscreen_state();
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            if (f.texture) {
                glActiveTexture(GL_TEXTURE0);
                glBindSampler(0, 0);
                glBindTexture(GL_TEXTURE_2D, f.texture);
                glBindVertexArray(empty_vao);
                draw_(f);
            }
            gl_check("native VI YUYV presentation");
            if (swap_) {
                sync_stats::Wait blocked("swap (vsync)");
                swap_();
            }
            read = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            previous = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            if (!read || !previous) throw std::runtime_error("GLES frame fence allocation failed");
            glFlush();
            sync_stats::presented();
        } catch (...) {
            failure = std::current_exception();
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (read_) glDeleteSync(read_);
        read_ = read;
        busy_ = false;
        failure_ = failure;
        changed_.notify_all();
        if (failure) break;
    }
    if (previous) glDeleteSync(previous);
    if (empty_vao) glDeleteVertexArrays(1, &empty_vao);
}
}
