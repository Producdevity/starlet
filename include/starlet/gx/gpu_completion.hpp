#pragma once
namespace starlet::gx {
class GpuCompletionBackend {
public:
    virtual ~GpuCompletionBackend() = default;
    // Returns once no result that the CPU can see is pending.
    virtual void wait_until_idle() = 0;
};
}
