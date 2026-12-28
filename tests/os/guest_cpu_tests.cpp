#include "starlet/os/game_memory.hpp"
#include "starlet/os/guest_cpu.hpp"
#include "starlet/os/host_allocation.hpp"
#include "starlet/os/os_core.hpp"

#include "starlet/sdk/os.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using namespace starlet::sdk;

namespace {

std::string trace;
int failures = 0;

void expect(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL: %s (trace \"%s\")\n", what, trace.c_str());
        ++failures;
    }
}

u8 stack_a[0x2000], stack_b[0x2000], stack_c[0x2000];
OSThread thread_a, thread_b, thread_c;
OSMessageQueue queue;
OSMessage messages[4];
OSMutex mutex;
OSCond cond;
int shared = 0;

void* mark(void* letter) {
    trace += *static_cast<const char*>(letter);
    return letter;
}

void priorities() {
    trace.clear();
    static const char a = 'a', b = 'b';
    OSCreateThread(&thread_a, mark, const_cast<char*>(&a), stack_a + sizeof stack_a, sizeof stack_a, 10, 0);
    OSCreateThread(&thread_b, mark, const_cast<char*>(&b), stack_b + sizeof stack_b, sizeof stack_b, 20, 0);
    expect(*thread_a.stackEnd == OS_THREAD_STACK_MAGIC, "stack end marked");
    OSResumeThread(&thread_b);
    trace += 'm';
    OSResumeThread(&thread_a);
    trace += 'M';
    void* result = nullptr;
    OSJoinThread(&thread_b, &result);
    OSJoinThread(&thread_a, nullptr);
    expect(trace == "maMb", "priority order");
    expect(result == &b, "join value");
}

void* echo(void*) {
    for (int i = 0; i < 3; ++i) {
        OSMessage message;
        OSReceiveMessage(&queue, &message, OS_MESSAGE_BLOCK);
        trace += static_cast<char>(reinterpret_cast<std::uintptr_t>(message));
    }
    return nullptr;
}

void messages_block() {
    trace.clear();
    OSInitMessageQueue(&queue, messages, 1);
    OSCreateThread(&thread_c, echo, nullptr, stack_c + sizeof stack_c, sizeof stack_c, 20, 0);
    OSResumeThread(&thread_c);
    for (char c : std::string("xyz"))
        OSSendMessage(&queue, reinterpret_cast<OSMessage>(std::uintptr_t(c)), OS_MESSAGE_BLOCK);
    OSJoinThread(&thread_c, nullptr);
    expect(trace == "xyz", "message order");
    expect(!OSReceiveMessage(&queue, nullptr, OS_MESSAGE_NOBLOCK), "empty queue does not block");
}

void* waiter(void*) {
    OSLockMutex(&mutex);
    while (shared == 0) OSWaitCond(&cond, &mutex);
    shared = 2;
    OSUnlockMutex(&mutex);
    return nullptr;
}

void mutex_and_condition() {
    OSInitMutex(&mutex);
    OSInitCond(&cond);
    shared = 0;
    OSCreateThread(&thread_a, waiter, nullptr, stack_a + sizeof stack_a, sizeof stack_a, 10, 0);
    OSResumeThread(&thread_a); // Runs at once and waits on the condition.
    OSLockMutex(&mutex);
    expect(mutex.count == 1, "mutex taken after the waiter released it");
    shared = 1;
    OSSignalCond(&cond);
    OSUnlockMutex(&mutex); // The waiter outranks this thread and finishes now.
    expect(shared == 2, "condition wakes the waiter");
    OSJoinThread(&thread_a, nullptr);
}

std::atomic<bool> handler_ran{false};

void interrupts() {
    OSInitMessageQueue(&queue, messages, 4);
    std::thread([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        starlet::os::raise_interrupt([] {
            handler_ran = starlet::os::in_interrupt();
            OSSendMessage(&queue, reinterpret_cast<OSMessage>(std::uintptr_t{7}), OS_MESSAGE_NOBLOCK);
        });
    }).detach();
    OSMessage message = nullptr;
    OSReceiveMessage(&queue, &message, OS_MESSAGE_BLOCK);
    expect(handler_ran, "handler ran on the interrupt thread");
    expect(message == reinterpret_cast<OSMessage>(std::uintptr_t{7}), "message from the handler");
}

OSAlarm alarm;
OSThreadQueue alarm_waiters;
volatile bool alarm_fired = false;

void alarms() {
    OSInitThreadQueue(&alarm_waiters);
    OSCreateAlarm(&alarm);
    const OSTime start = OSGetTime();
    OSSetAlarm(&alarm, OSMillisecondsToTicks(30), [](OSAlarm*, OSContext*) {
        alarm_fired = true;
        OSWakeupThread(&alarm_waiters);
    });
    const BOOL enabled = OSDisableInterrupts();
    while (!alarm_fired) OSSleepThread(&alarm_waiters);
    OSRestoreInterrupts(enabled);
    const OSTime elapsed = OSGetTime() - start;
    expect(elapsed >= OSMillisecondsToTicks(30), "alarm not early");
    expect(elapsed < OSMillisecondsToTicks(500), "alarm not late");
}

void disabled_interrupts() {
    handler_ran = false;
    const BOOL enabled = OSDisableInterrupts();
    starlet::os::raise_interrupt([] { handler_ran = true; });
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
    while (std::chrono::steady_clock::now() < until) OSGetTime();
    expect(!handler_ran, "no delivery while disabled");
    OSRestoreInterrupts(enabled);
    expect(handler_ran, "delivery on enable");
}

// As games wait for retraces.
void wait_for_interrupt() {
    static volatile int count = 0;
    count = 0;
    std::thread([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        starlet::os::raise_interrupt([] { count = count + 1; });
    }).detach();
    const OSTime start = OSGetTime();
    while (count == 0) starlet::os::wait_for_interrupt();
    expect(count == 1, "the handler ran once");
    expect(OSGetTime() - start >= OSMillisecondsToTicks(15), "waited for the interrupt");
}

void stacks_return() {
    static int ran = 0;
    ran = 0;
    for (int i = 0; i < 200; ++i) {
        OSCreateThread(
            &thread_c,
            [](void*) -> void* {
                ++ran;
                return nullptr;
            },
            nullptr, stack_c + sizeof stack_c, sizeof stack_c, 5, OS_THREAD_ATTR_DETACH);
        OSResumeThread(&thread_c);
    }
    for (int i = 0; i < 100; ++i) {
        OSCreateThread(
            &thread_a,
            [](void*) -> void* {
                ++ran;
                return nullptr;
            },
            nullptr, stack_a + sizeof stack_a, sizeof stack_a, 5, 0);
        OSResumeThread(&thread_a);
        OSJoinThread(&thread_a, nullptr);
    }
    expect(ran == 300, "300 short-lived threads ran in a pool of 63 stacks");
}

std::vector<std::pair<char, std::uint32_t>> switches;
void record_switch(char kind, std::uint32_t value) { switches.push_back({kind, value}); }

void* answer(void*) {
    for (;;) {
        OSMessage message;
        OSReceiveMessage(&queue, &message, OS_MESSAGE_BLOCK);
        if (!message) return nullptr;
        ++shared;
    }
}

void preempting_messages() {
    OSInitMessageQueue(&queue, messages, 4);
    shared = 0;
    OSCreateThread(&thread_a, answer, nullptr, stack_a + sizeof stack_a, sizeof stack_a, 15, 0);
    OSResumeThread(&thread_a); // Runs at once and sleeps on the empty queue.
    starlet::os::set_switch_trace(record_switch);
    OSSendMessage(&queue, reinterpret_cast<OSMessage>(std::uintptr_t{1}), OS_MESSAGE_BLOCK);
    starlet::os::set_switch_trace(nullptr);
    expect(shared == 1, "the receiver answered before the sender went on");
    std::string kinds;
    for (const auto& s : switches) kinds += s.first;
    expect(kinds == "xhgxhg", "sender let go, receiver ran, sender resumed");
    if (kinds == "xhgxhg") {
        expect((switches[0].second & 0xff) == (17 | 0x80), "the sender stayed ready");
        expect((switches[1].second & 0x7f) == 16 && (switches[2].second & 0x7f) == 16, "the receiver got the CPU");
        expect((switches[3].second & 0xff) == 16, "the receiver slept");
        expect((switches[4].second & 0x7f) == 17 && (switches[5].second & 0x7f) == 17, "the sender got it back");
    }
    // As in games' draw-sync managers.
    static std::atomic<int> inside{0};
    static std::atomic<bool> overlap{false};
    std::atomic<bool> stop{false};
    std::thread interrupter([&] {
        while (!stop.load()) {
            starlet::os::raise_interrupt([] {
                if (inside.fetch_add(1) != 0) overlap = true;
                inside.fetch_sub(1);
            });
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
    });
    for (int i = 0; i < 2000; ++i) {
        if (inside.fetch_add(1) != 0) overlap = true;
        inside.fetch_sub(1);
        OSSendMessage(&queue, reinterpret_cast<OSMessage>(std::uintptr_t{1}), OS_MESSAGE_BLOCK);
    }
    stop = true;
    interrupter.join();
    OSSendMessage(&queue, nullptr, OS_MESSAGE_BLOCK);
    OSJoinThread(&thread_a, nullptr);
    expect(shared == 2001, "every message answered in turn");
    expect(!overlap, "guest code never ran on two threads at once");
}

// Sunshine's draw-sync callback sends with OS_MESSAGE_BLOCK from the interrupt.
int next_message = 0;
bool in_order = true;

void* read_in_order(void*) {
    for (;;) {
        OSMessage message;
        OSReceiveMessage(&queue, &message, OS_MESSAGE_BLOCK);
        if (!message) return nullptr;
        in_order = in_order && message == reinterpret_cast<OSMessage>(std::uintptr_t(++shared));
    }
}

void raise_message() {
    std::thread([] {
        starlet::os::raise_interrupt([] {
            const OSMessage message = reinterpret_cast<OSMessage>(std::uintptr_t(++next_message));
            expect(OSSendMessage(&queue, message, OS_MESSAGE_BLOCK), "a blocking send from a handler succeeds");
        });
    }).join();
}

// priority: the reader's. The interrupted thread has 16.
void blocking_sends_from_handlers(OSPriority priority, bool one_at_a_time) {
    OSInitMessageQueue(&queue, messages, 4);
    shared = next_message = 0;
    in_order = true;
    OSCreateThread(&thread_a, read_in_order, nullptr, stack_a + sizeof stack_a, sizeof stack_a, priority, 0);
    OSResumeThread(&thread_a);
    if (one_at_a_time) {
        for (int i = 0; i < 20; ++i) raise_message(), starlet::os::checkpoint();
    } else {
        const BOOL enabled = OSDisableInterrupts();
        for (int i = 0; i < 20; ++i) raise_message();
        OSRestoreInterrupts(enabled);
    }
    if (priority > 16) {
        expect(shared == 0 && queue.usedCount == 4, "the reader has not run");
        expect(!OSSendMessage(&queue, nullptr, OS_MESSAGE_NOBLOCK), "a full queue refuses a send that may not block");
    }
    OSSendMessage(&queue, nullptr, OS_MESSAGE_BLOCK);
    OSJoinThread(&thread_a, nullptr);
    expect(shared == 20 && in_order, "every message arrived once, in order");
}

void initialized_queue_is_empty() {
    OSInitMessageQueue(&queue, messages, 4);
    next_message = 0;
    for (int i = 0; i < 6; ++i) raise_message(), starlet::os::checkpoint();
    OSInitMessageQueue(&queue, messages, 4);
    expect(!OSReceiveMessage(&queue, nullptr, OS_MESSAGE_NOBLOCK), "no message from before");
    OSSendMessage(&queue, reinterpret_cast<OSMessage>(std::uintptr_t{9}), OS_MESSAGE_BLOCK);
    OSMessage message = nullptr;
    OSReceiveMessage(&queue, &message, OS_MESSAGE_BLOCK);
    expect(message == reinterpret_cast<OSMessage>(std::uintptr_t{9}) && queue.usedCount == 0, "only the new message");
}

void* note_woken(void*) {
    trace += 'w';
    return nullptr;
}

void interrupts_in_place() {
    trace.clear();
    switches.clear();
    OSInitThreadQueue(&alarm_waiters);
    OSCreateThread(
        &thread_b,
        [](void*) -> void* {
            OSSleepThread(&alarm_waiters);
            return note_woken(nullptr);
        },
        nullptr, stack_b + sizeof stack_b, sizeof stack_b, 10, 0);
    OSResumeThread(&thread_b); // Runs at once and sleeps.
    static std::thread::id handler_thread;
    static OSThread* handler_current = nullptr;
    static bool handler_in_interrupt = false;
    const BOOL enabled = OSDisableInterrupts();
    std::thread([] {
        starlet::os::raise_interrupt([] {
            handler_thread = std::this_thread::get_id();
            handler_current = OSGetCurrentThread();
            handler_in_interrupt = starlet::os::in_interrupt();
            trace += 'h';
            OSWakeupThread(&alarm_waiters);
            trace += 'H';
        });
    }).join();
    starlet::os::set_switch_trace(record_switch);
    OSRestoreInterrupts(enabled);
    trace += 'm';
    starlet::os::set_switch_trace(nullptr);
    OSJoinThread(&thread_b, nullptr);
    expect(handler_thread == std::this_thread::get_id(), "the handler ran on the interrupted thread");
    expect(handler_current == OSGetCurrentThread(), "OSGetCurrentThread in the handler names the interrupted thread");
    expect(handler_in_interrupt, "in_interrupt during the handler");
    expect(!starlet::os::in_interrupt(), "not in an interrupt after it");
    expect(trace == "hHwm", "the woken thread runs after the handler, before the interrupted thread goes on");
    std::string kinds;
    for (const auto& s : switches) kinds += s.first;
    expect(kinds == "ijxhgxhg", "no hand-over for the interrupt; one each way for the woken thread");
}

std::thread::id main_host;
void* main_stack = nullptr;

void* ping_pong(void*) {
    int local = 0;
    expect(std::this_thread::get_id() == main_host, "a guest thread runs on the guest CPU thread");
    expect(&local != main_stack && starlet::os::game_visible(&local, sizeof local), "its own stack, in game memory");
    for (int i = 0; i < 1000; ++i) {
        errno = 1000 + i;
        OSMessage message;
        OSReceiveMessage(&queue, &message, OS_MESSAGE_BLOCK);
        expect(errno == 1000 + i, "errno kept across a switch");
        expect(starlet::os::allocating_for_guest(), "allocation routing kept across a switch");
        if (!message) break;
        ++shared;
    }
    return nullptr;
}

void switching() {
    int local = 0;
    main_host = std::this_thread::get_id();
    main_stack = &local;
    OSInitMessageQueue(&queue, messages, 1);
    shared = 0;
    OSCreateThread(&thread_a, ping_pong, nullptr, stack_a + sizeof stack_a, sizeof stack_a, 10, 0);
    OSResumeThread(&thread_a);
    for (int i = 0; i < 999; ++i) {
        errno = 7;
        OSSendMessage(&queue, reinterpret_cast<OSMessage>(std::uintptr_t{1}), OS_MESSAGE_BLOCK);
        expect(errno == 7, "the sender's errno kept");
        if (errno != 7) break;
    }
    OSSendMessage(&queue, nullptr, OS_MESSAGE_BLOCK);
    OSJoinThread(&thread_a, nullptr);
    expect(shared == 999, "1000 switches each way");
    expect(starlet::os::allocating_for_guest(), "the main thread's routing kept");
}

// A lost wakeup hangs this test.
void interrupts_wake_the_cpu() {
    OSInitThreadQueue(&alarm_waiters);
    static std::atomic<int> raised{0}, published{0};
    static int handled = 0;
    static OSThread* current_in_handler = nullptr;
    handled = 0;
    raised = 0;
    published = 0;
    std::atomic<bool> stop{false};
    std::thread host([&] {
        int delay = 0;
        while (!stop.load()) {
            if (raised.load() != published.load()) {
                std::this_thread::yield();
                continue;
            }
            std::this_thread::sleep_for(std::chrono::microseconds(delay));
            delay = (delay + 37) % 300;
            ++raised;
            starlet::os::raise_interrupt([] {
                ++handled;
                current_in_handler = OSGetCurrentThread();
                OSWakeupThread(&alarm_waiters);
            });
        }
    });
    const BOOL enabled = OSDisableInterrupts();
    for (int round = 1; round <= 500; ++round) {
        while (handled < round) OSSleepThread(&alarm_waiters);
        published.store(handled);
    }
    OSRestoreInterrupts(enabled);
    stop = true;
    host.join();
    expect(handled == 500 || handled == 501, "every interrupt woke the sleeping CPU");
    expect(current_in_handler == OSGetCurrentThread(), "the interrupt thread names the last guest thread");
}

void priority_preemption() {
    trace.clear();
    OSInitThreadQueue(&alarm_waiters);
    OSCreateThread(
        &thread_b,
        [](void*) -> void* {
            OSSleepThread(&alarm_waiters);
            trace += 'H';
            return nullptr;
        },
        nullptr, stack_b + sizeof stack_b, sizeof stack_b, 5, 0);
    OSResumeThread(&thread_b); // Runs at once and sleeps.
    OSCreateThread(
        &thread_c,
        [](void*) -> void* {
            trace += 'L';
            std::thread([] { starlet::os::raise_interrupt([] { OSWakeupThread(&alarm_waiters); }); }).join();
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (trace.find('H') == std::string::npos && std::chrono::steady_clock::now() < until) OSGetTime();
            trace += 'l';
            return nullptr;
        },
        nullptr, stack_c + sizeof stack_c, sizeof stack_c, 20, 0);
    OSResumeThread(&thread_c);
    trace += 'm';
    OSJoinThread(&thread_c, nullptr);
    OSJoinThread(&thread_b, nullptr);
    expect(trace == "mLHl", "the woken thread preempted the busy lower one at its checkpoint");
    trace.clear();
    OSCreateThread(&thread_a, mark, const_cast<char*>("a"), stack_a + sizeof stack_a, sizeof stack_a, 16, 0);
    OSResumeThread(&thread_a);
    trace += 'm';
    OSYieldThread();
    trace += 'M';
    OSJoinThread(&thread_a, nullptr);
    expect(trace == "maM", "equal priority waits for a yield");
}

OSThread* switched_from[8];
OSThread* switched_to[8];
int switch_count = 0;

void note_thread_switch(OSThread* from, OSThread* to) {
    if (switch_count < 8) {
        switched_from[switch_count] = from;
        switched_to[switch_count] = to;
    }
    ++switch_count;
}

// JKRThreadSwitch keeps a current heap per thread with this callback.
void switch_callback_sees_switches() {
    static const char a = 'a';
    OSThread* main_thread = OSGetCurrentThread();
    switch_count = 0;
    expect(OSSetSwitchThreadCallback(note_thread_switch) == nullptr, "no switch callback before");
    OSCreateThread(&thread_a, mark, const_cast<char*>(&a), stack_a + sizeof stack_a, sizeof stack_a, 10, 0);
    OSResumeThread(&thread_a);
    OSJoinThread(&thread_a, nullptr);
    expect(OSSetSwitchThreadCallback(nullptr) == note_thread_switch, "previous switch callback");
    expect(switch_count == 4, "two calls for each of two switches");
    expect(switched_from[0] == main_thread && !switched_to[0], "main leaves");
    expect(!switched_from[1] && switched_to[1] == &thread_a, "a comes");
    expect(switched_from[2] == &thread_a && !switched_to[2], "a leaves");
    expect(!switched_from[3] && switched_to[3] == main_thread, "main comes back");
}

// JKRThreadSwitch's callback: one pass over the threads' records that saves the current heap of the thread that leaves
// and restores the heap of the one that comes. Here a heap is the number of the thread that owns it.
struct HeapRecord {
    OSThread* thread;
    int own, saved;
};
HeapRecord heap_records[3];
int current_heap = 0;

void keep_heaps(OSThread* from, OSThread* to) {
    expect(OSGetCurrentThread() == from, "the current thread is still the one switched from");
    for (HeapRecord& record : heap_records) {
        if (record.thread == from) record.saved = current_heap;
        if (record.thread == to && record.saved) current_heap = record.saved;
    }
}

void expect_own_heaps(int own) {
    expect(current_heap == own, "a thread gets its own heap back");
    for (const HeapRecord& record : heap_records)
        expect(!record.saved || record.saved == record.own, "every record holds its own thread's heap");
}

void* heap_thread_a(void*) {
    current_heap = 2;
    OSMessage message;
    OSReceiveMessage(&queue, &message, OS_MESSAGE_BLOCK);
    expect_own_heaps(2);
    return nullptr;
}

void* heap_thread_b(void*) {
    current_heap = 3;
    OSSendMessage(&queue, nullptr, OS_MESSAGE_BLOCK); // thread_a preempts.
    expect_own_heaps(3);
    return nullptr;
}

// The records of the threads that come precede those of the threads they take over from: main to a, main to b and b
// to a.
void switch_callback_keeps_heaps_apart() {
    OSInitMessageQueue(&queue, messages, 1);
    heap_records[0] = {&thread_a, 2, 0};
    heap_records[1] = {&thread_b, 3, 0};
    heap_records[2] = {OSGetCurrentThread(), 1, 0};
    current_heap = 1;
    OSSetSwitchThreadCallback(keep_heaps);
    OSCreateThread(&thread_a, heap_thread_a, nullptr, stack_a + sizeof stack_a, sizeof stack_a, 10, 0);
    OSCreateThread(&thread_b, heap_thread_b, nullptr, stack_b + sizeof stack_b, sizeof stack_b, 11, 0);
    OSResumeThread(&thread_a);
    expect_own_heaps(1);
    OSResumeThread(&thread_b);
    expect_own_heaps(1);
    OSJoinThread(&thread_a, nullptr);
    OSJoinThread(&thread_b, nullptr);
    OSSetSwitchThreadCallback(nullptr);
}

int run_tests() {
    priorities();
    messages_block();
    mutex_and_condition();
    interrupts();
    alarms();
    disabled_interrupts();
    wait_for_interrupt();
    stacks_return();
    preempting_messages();
    for (const OSPriority priority : {15, 20})
        for (const bool one_at_a_time : {false, true}) blocking_sends_from_handlers(priority, one_at_a_time);
    initialized_queue_is_empty();
    interrupts_in_place();
    switching();
    interrupts_wake_the_cpu();
    priority_preemption();
    switch_callback_sees_switches();
    switch_callback_keeps_heaps_apart();
    return failures;
}

}

int main() {
    static std::vector<unsigned char> arena(std::size_t{4} << 20);
    starlet::os::set_arena(arena.data(), arena.size());
    const std::uintptr_t hints[] = {0x10000000, 0x20000000, 0x30000000};
    starlet::os::set_stack_pool(std::size_t{64} << 20, 0x40000000, hints, 3);
    starlet::os::initialize_os({});
    const int result = starlet::os::run_main_thread(run_tests);
    std::printf("%s\n", result ? "guest_cpu: failures" : "guest_cpu: ok");
    std::fflush(stdout);
    std::_Exit(result ? 1 : 0);
}
