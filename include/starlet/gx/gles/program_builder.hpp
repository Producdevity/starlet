#pragma once

#include "starlet/gx/gles/program_cache.hpp"
#include "starlet/gx/draw.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace starlet::gx {

class ProgramList;

struct GlesProgramBuilderStats {
    bool running = false;
    bool planned = false; // The lists are read; to_build is known.
    bool lists_done = false;
    std::size_t listed = 0, to_build = 0, finished = 0, built = 0, internal_built = 0, rejected = 0, failed = 0,
                requested = 0;
    // Renderer requests no worker has taken, and those not finished (queued <= pending).
    std::size_t queued = 0, pending = 0;
};

// After background() ends the start-up phase.
struct GlesProgramBuilderPolicy {
    // Workers for the renderer's requests, at most the start-up workers. Each runs beside the game.
    unsigned request_workers = 1;
    // Instead of nice 10.
    bool normal_priority = false;
    bool newest_first = false;
};
// A renderer's own programs, such as its texture copies, are listed as this word and three that only the renderer
// knows. They are cached apart from the programs of draws.
inline constexpr std::uint32_t internal_program_word = 0xc09b5e7fu;
struct GlesInternalPrograms {
    struct Sources {
        std::string vertex, fragment;
    };
    GlesProgramCache* cache = nullptr;
    std::function<std::optional<Sources>(const std::vector<std::uint32_t>& words)> sources; // Any thread.
};
// From the queue's front (oldest) or back (newest).
template <typename Queue> typename Queue::value_type take_request(Queue& queue, bool newest_first) {
    auto job = std::move(newest_first ? queue.back() : queue.front());
    if (newest_first) queue.pop_back();
    else queue.pop_front();
    return job;
}

// By source key: queued until a worker takes one, then in flight until done.
class ProgramRequests {
public:
    struct Request {
        std::uint64_t key = 0;
        std::string vertex, fragment;
        std::vector<std::uint32_t> words;
    };
    // False when already queued or in flight.
    bool add(std::uint64_t key, std::string vertex, std::string fragment, std::vector<std::uint32_t> words = {});
    // The request is then in flight. False when none is queued.
    bool take(Request& request, bool newest_first);
    // Removes a queued request. False when in flight or not requested.
    bool claim(std::uint64_t key);
    void done(std::uint64_t key) { pending_.erase(key); }
    bool pending(std::uint64_t key) const { return pending_.count(key) != 0; }
    bool queued() const { return !queue_.empty(); }
    std::size_t queued_count() const { return queue_.size(); }
    std::size_t pending_count() const { return pending_.size(); }
    void clear() {
        queue_.clear();
        pending_.clear();
    }

private:
    std::deque<Request> queue_;
    std::unordered_set<std::uint64_t> pending_;
};

// Builds programs into a program cache on threads with their own EGL contexts sharing the current one: first the fast
// programs of the program lists missing from the cache, then the renderer's requests. Until background(), every
// worker builds at normal priority; use this phase while nothing else runs, because builds stall a running game's GL
// thread on Mali drivers. Afterwards request_workers threads continue. Listed programs already in the cache are read
// into memory by threads of their own. When every listed program is built, cache entries that no list names are
// deleted, provided every list was read and the cache directory's own programs.list is among them. Construct with the
// renderer's context current; without EGL or a shareable context, running() is false.
class GlesProgramBuilder {
public:
    GlesProgramBuilder(GlesProgramCache&, std::vector<std::string> lists, FramebufferFetch, unsigned workers = 2,
                       GlesProgramBuilderPolicy policy = {}, GlesInternalPrograms internal = {},
                       ProgramList* recorded = nullptr);
    // Stops after the programs in progress.
    ~GlesProgramBuilder();
    GlesProgramBuilder(const GlesProgramBuilder&) = delete;
    GlesProgramBuilder& operator=(const GlesProgramBuilder&) = delete;
    bool running() const { return !threads_.empty() && !stop_; }
    void background();
    // words name the program in the recorded list once it is built.
    void request(const std::string& vertex, const std::string& fragment, const std::vector<std::uint32_t>& words);
    // Requested, and neither stored nor failed yet.
    bool building(const std::string& vertex, const std::string& fragment) const;
    // Takes back a request no worker has started, for the caller to link itself. False otherwise.
    bool claim(const std::string& vertex, const std::string& fragment);
    GlesProgramBuilderStats stats() const;

private:
    struct Context;
    struct Entry {
        std::vector<std::uint32_t> words;
        bool internal = false;
    };
    void work(unsigned index);
    void plan();
    void read_ahead();
    void finish_lists();
    void queue_read(std::uint64_t key);
    bool serve_request();
    bool build(GlesProgramCache&, const std::string& vertex, const std::string& fragment,
               std::atomic<std::size_t>& count);
    GlesProgramCache& cache_;
    std::vector<std::string> lists_;
    FramebufferFetch fetch_;
    GlesProgramBuilderPolicy policy_;
    GlesInternalPrograms internal_;
    ProgramList* recorded_;
    std::vector<std::unique_ptr<Context>> contexts_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    ProgramRequests requests_;
    std::deque<std::pair<GlesProgramCache*, std::uint64_t>> reads_;
    std::vector<Entry> todo_; // Read-only after planned_, like the next two.
    std::unordered_set<std::uint64_t> listed_keys_;
    bool every_list_read_ = false;
    std::atomic<std::size_t> next_{0}, finished_{0};
    std::atomic<bool> stop_{false}, planned_{false}, background_{false};
    std::atomic<std::size_t> listed_{0}, built_{0}, internal_built_{0}, rejected_{0}, failed_{0}, requested_{0};
    std::chrono::steady_clock::time_point start_;
    std::vector<std::thread> threads_;
    std::vector<std::thread> readers_;
    std::thread cleaner_;
    std::atomic<std::size_t> read_{0};
    std::atomic<unsigned> reading_{0};
};

} // namespace starlet::gx
