// The parts of Dolphin's system the DSP interpreter touches. dsp_replay.cpp advances the time base.
#pragma once
#include "Common/CommonTypes.h"
namespace DSPReplay {
extern u64 time_base;
}
namespace CoreTiming {
class CoreTimingManager {
public:
    void ForceExceptionCheck(s64) {}
};
}
namespace SystemTimers {
class SystemTimersManager {
public:
    u64 GetFakeTimeBase() const { return DSPReplay::time_base; }
};
}
namespace Core {
class System {
public:
    static System& GetInstance() {
        static System s;
        return s;
    }
    SystemTimers::SystemTimersManager& GetSystemTimers() { return timers; }
    CoreTiming::CoreTimingManager& GetCoreTiming() { return timing; }

private:
    SystemTimers::SystemTimersManager timers;
    CoreTiming::CoreTimingManager timing;
};
}
