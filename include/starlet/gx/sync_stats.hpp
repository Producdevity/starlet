#pragma once

#include <string>

namespace starlet::gx::sync_stats {

// STARLET_GX_SYNC_STATS=1 prints every 10 s how long threads wait for each other. Causes and tags are
// string literals.
bool enabled();

// Names the cause of generic waits inside the scope; the innermost one wins.
struct Context {
    explicit Context(const char* cause);
    ~Context();
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    const char* previous;
};
const char* context(const char* fallback);

// Counts the scope's wall time as waiting.
struct Wait {
    explicit Wait(const char* cause);
    ~Wait();
    Wait(const Wait&) = delete;
    Wait& operator=(const Wait&) = delete;
    const char* cause;
    long long start;
};

// Counts the scope's wall time and, as "<tag> blocked", the part off the CPU, such as driver waits.
struct Task {
    explicit Task(const char* tag);
    ~Task();
    Task(const Task&) = delete;
    Task& operator=(const Task&) = delete;
    const char* tag;
    long long start, cpu;
};

// GL thread, after each swap: counts the interval since the last one in 16.7 ms retraces.
void presented();

void note(const char* cause, double ms);
// Counts an event, and prints the report when it is due.
void tick(const char* counter);
// A "name=value" line for each report; replaces the last one of that name.
void state(const std::string& text);

} // namespace starlet::gx::sync_stats
