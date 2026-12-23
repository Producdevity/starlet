#pragma once

// The CMake option STARLET_GX_TRACE turns these hooks on.

#if defined(STARLET_GX_TRACE)

#include "format.hpp"

#include <functional>

namespace starlet::gx {
class GlesRenderer;
}

namespace starlet::gx::trace {

struct DecoderTap;
DecoderTap* attach(Decoder*, MemoryReader&, CommandSink&, const Limits&, EfbLayout);
void detach(DecoderTap*);
MemoryReader& memory(DecoderTap&);
CommandSink& sink(DecoderTap&);

// Records a public decoder call unless it is nested in another one.
class DecoderCall {
public:
    DecoderCall(DecoderTap* tap, const Decoder& decoder, Op op, ByteView bytes = {}, std::uint32_t argument = 0);
    ~DecoderCall();
    void result(bool value) { result_ = value; }
    DecoderCall(const DecoderCall&) = delete;
    DecoderCall& operator=(const DecoderCall&) = delete;

private:
    DecoderTap* tap_;
    const Decoder& decoder_;
    bool recorded_ = false, result_ = false;
};

// Pointers become addresses in Space::canonical.
class Encoder {
public:
    explicit Encoder(Writer& w) : w(w) {}
    Writer& w;
    void pointer(const void* data, std::size_t size);
    // Also records the bytes, as memory the call reads.
    void memory(const void* data, std::size_t size);
    // A copy destination with a known address.
    void target(const void* data, std::size_t size, std::uint32_t address);
};

void renderer_created(const GlesRenderer*, const GlesLimits&);
void renderer_destroyed(const GlesRenderer*);

// Records a public renderer call unless it is nested in another one.
class RendererCall {
public:
    RendererCall(const GlesRenderer* renderer, Op op, const std::function<void(Encoder&)>& arguments = {});
    ~RendererCall();
    void result(std::int32_t value);
    std::int32_t returned(std::int32_t value) { result(value); return value; }
    RendererCall(const RendererCall&) = delete;
    RendererCall& operator=(const RendererCall&) = delete;

private:
    bool entered_ = false, outermost_ = false, recorded_ = false, boundary_ = false;
};

} // namespace starlet::gx::trace

#define STARLET_GX_TRACE_RENDERER(op, ...) ::starlet::gx::trace::RendererCall starlet_trace_call(this, ::starlet::gx::trace::Op::op, ##__VA_ARGS__)
#define STARLET_GX_TRACE_RETURN(value) starlet_trace_call.returned(value)

#else

#define STARLET_GX_TRACE_RENDERER(op, ...) ((void)0)
#define STARLET_GX_TRACE_RETURN(value) (value)

#endif
