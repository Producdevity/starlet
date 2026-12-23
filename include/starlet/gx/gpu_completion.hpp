#pragma once
namespace starlet::gx {
class GpuCompletionBackend {
public:
    virtual ~GpuCompletionBackend() = default;
    // Returns once no result that the CPU can see is pending. Work whose results stay on the GPU may
    // still be running.
    virtual void wait_until_idle() = 0;
};
}
