#include "starlet/nand/nand.hpp"
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace starlet::sdk;

namespace {
void require(bool value, const char* why) {
    if (!value) {
        std::fprintf(stderr, "NAND completions: %s\n", why);
        std::abort();
    }
}
struct Completion {
    NANDCommandBlock block{};
    std::mutex mutex;
    std::condition_variable changed;
    s32 result = 999;
    bool done = false, release = true, entered = false;
    std::thread::id caller = std::this_thread::get_id();
    Completion() { NANDSetUserData(&block, this); }
    static void receive(s32 result, NANDCommandBlock* block) {
        auto& self = *static_cast<Completion*>(NANDGetUserData(block));
        require(self.caller != std::this_thread::get_id(), "callback runs on worker");
        std::unique_lock<std::mutex> lock(self.mutex);
        self.entered = true;
        self.changed.notify_all();
        self.changed.wait(lock, [&] { return self.release; });
        self.result = result;
        self.done = true;
        self.changed.notify_all();
    }
    s32 wait() {
        std::unique_lock<std::mutex> lock(mutex);
        require(changed.wait_for(lock, std::chrono::seconds(5), [&] { return done; }), "completion timeout");
        return result;
    }
};
std::string contents(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    require(file.good(), "fixture file readable");
    return {std::istreambuf_iterator<char>(file), {}};
}
unsigned entries(const std::string& path) {
    DIR* directory = opendir(path.c_str());
    require(directory, "fixture folder readable");
    unsigned count = 0;
    while (const dirent* entry = readdir(directory)) count += entry->d_name[0] != '.';
    closedir(directory);
    return count;
}
s32 safe_open(const char* path, NANDFileInfo& file, u8 access) {
    std::array<unsigned char, 3> buffer{};
    Completion opened;
    require(NANDPrivateSafeOpenAsync(path, &file, access, buffer.data(), buffer.size(), Completion::receive,
                                     &opened.block) == 0,
            "safe open submitted");
    return opened.wait();
}
s32 safe_close(NANDFileInfo& file) {
    Completion closed;
    require(NANDSafeCloseAsync(&file, Completion::receive, &closed.block) == 0, "safe close submitted");
    return closed.wait();
}
// The file holds "abcdefg" before and after.
void write_safe(const std::string& root) {
    const auto save = root + "/data/save", copies = root + "/tmp/sys";
    NANDFileInfo file{};
    std::array<char, 8> bytes{};
    require(safe_open("save", file, NAND_ACCESS_RW) == 0 && entries(copies) == 1, "write-safe open makes one copy");
    require(NANDRead(&file, bytes.data(), 8) == 7 && !std::memcmp(bytes.data(), "abcdefg", 7),
            "copy has every byte and starts at 0");
    require(NANDSeek(&file, 1, 0) == 1 && NANDWrite(&file, "XY", 2) == 2, "copy written");
    require(contents(save) == "abcdefg", "original unchanged before the safe close");
    require(NANDDelete("save") == NAND_RESULT_OPENFD, "original protected while its copy is open");
    require(NANDClose(&file) == NAND_RESULT_INVALID, "plain close refuses a safe file");
    require(safe_close(file) == 0 && contents(save) == "aXYdefg" && entries(copies) == 0,
            "safe close replaces the file");
    require(safe_close(file) == NAND_RESULT_INVALID, "second safe close rejected");

    require(safe_open("save", file, NAND_ACCESS_WRITE) == 0, "write-only safe open");
    require(NANDRead(&file, bytes.data(), 1) == NAND_RESULT_ACCESS, "write-only copy");
    require(NANDWrite(&file, "abc", 3) == 3 && safe_close(file) == 0 && contents(save) == "abcdefg",
            "bytes that were not written stay");

    require(safe_open("absent", file, NAND_ACCESS_RW) == NAND_RESULT_NOEXISTS && entries(copies) == 0,
            "a missing file is not created");
    require(NANDOpen("save", &file, NAND_ACCESS_READ) == 0 && safe_close(file) == NAND_RESULT_INVALID,
            "safe close refuses a plain file");
    require(NANDClose(&file) == 0, "plain close");

    require(safe_open("save", file, NAND_ACCESS_RW) == 0 && NANDWrite(&file, "lost", 4) == 4,
            "copy without a safe close");
    starlet::nand::stop();
    require(contents(save) == "abcdefg" && entries(copies) == 0, "shutdown discards the copy");
    std::ofstream(copies + "/00000001") << "left by a crash";
    starlet::nand::start(root.c_str());
    require(entries(copies) == 0, "start discards copies of an earlier process");
}
struct Chain {
    NANDCommandBlock block{};
    NANDFileInfo file{};
    std::array<char, 8> bytes{};
    Completion completion;
    unsigned stage = 0;
    Chain() { NANDSetUserData(&block, this); }
    static void next(s32 result, NANDCommandBlock* block) {
        auto& self = *static_cast<Chain*>(NANDGetUserData(block));
        switch (self.stage++) {
        case 0:
            require(result == 0, "chain open");
            require(NANDSeekAsync(&self.file, 2, 0, next, block) == 0, "callback reuses block for seek");
            break;
        case 1:
            require(result == 2, "absolute seek result");
            require(NANDReadAsync(&self.file, self.bytes.data(), self.bytes.size(), next, block) == 0, "callback read");
            break;
        case 2:
            require(result == 5 && !std::memcmp(self.bytes.data(), "cdefg", 5), "chain exact bytes and EOF");
            require(NANDSeek(&self.file, -2, 2) == 5 && NANDSeek(&self.file, -1, 1) == 4, "end and relative seek");
            require(NANDSeek(&self.file, -9, 0) == NAND_RESULT_INVALID &&
                        NANDSeek(&self.file, 0, 4) == NAND_RESULT_INVALID,
                    "invalid seek rejected");
            require(NANDSafeCloseAsync(&self.file, next, block) == 0, "callback close");
            break;
        case 3: Completion::receive(result, &self.completion.block); break;
        default: require(false, "one callback per request");
        }
    }
};
}
int main() {
    char root[] = "/tmp/starlet-nand-async-XXXXXX";
    require(mkdtemp(root), "fixture directory");
    for (unsigned lifetime = 0; lifetime < 2; ++lifetime) {
        starlet::nand::start(root);
        if (!lifetime) {
            NANDFileInfo writer{};
            require(NANDCreate("save", 60, 0) == 0 && NANDOpen("save", &writer, NAND_ACCESS_WRITE) == 0, "seed writer");
            Completion write;
            require(NANDWriteAsync(&writer, "abcdefg", 7, Completion::receive, &write.block) == 0 && write.wait() == 7,
                    "asynchronous write");
            require(NANDClose(&writer) == 0, "writer flush");
        }
        Completion missing;
        NANDFileInfo none{};
        std::array<unsigned char, 32> scratch{};
        require(NANDPrivateSafeOpenAsync("/shared2/menu/FaceLib/RFL_DB.dat", &none, 1, scratch.data(), scratch.size(),
                                         Completion::receive, &missing.block) == 0,
                "missing private database submitted");
        require(missing.wait() == NAND_RESULT_NOEXISTS, "private path absent, not host access");
        require(NANDPrivateSafeOpenAsync("save", &none, 4, scratch.data(), scratch.size(), Completion::receive,
                                         &missing.block) == NAND_RESULT_INVALID,
                "unknown access rejected");
        write_safe(root);
        Completion escape;
        require(NANDPrivateOpenAsync("/etc/passwd", &none, 1, Completion::receive, &escape.block) == 0 &&
                    escape.wait() == NAND_RESULT_ACCESS,
                "async host namespace rejected");
        Chain chain;
        require(NANDPrivateSafeOpenAsync("save", &chain.file, 1, scratch.data(), scratch.size(), Chain::next,
                                         &chain.block) == 0,
                "chain submitted");
        require(chain.completion.wait() == 0 && chain.stage == 4, "open/seek/read/close callback chain");
        Completion held;
        held.release = false;
        require(NANDOpenAsync("save", &none, 1, Completion::receive, &held.block) == 0, "held callback submission");
        {
            std::unique_lock<std::mutex> lock(held.mutex);
            require(held.changed.wait_for(lock, std::chrono::seconds(5), [&] { return held.entered; }),
                    "held callback entered");
        }
        Completion queued;
        u32 length = 0;
        require(NANDGetLengthAsync(&none, &length, Completion::receive, &queued.block) == 0, "queued request");
        require(NANDGetLengthAsync(&none, &length, Completion::receive, &queued.block) == NAND_RESULT_BUSY,
                "pending block cannot be overwritten");
        std::array<Completion, 32> capacity;
        for (unsigned i = 0; i < 31; ++i)
            require(NANDGetLengthAsync(&none, &length, Completion::receive, &capacity[i].block) == 0,
                    "fill bounded queue");
        require(NANDGetLengthAsync(&none, &length, Completion::receive, &capacity[31].block) == NAND_RESULT_BUSY,
                "full queue rejected without replacing a request");
        {
            std::lock_guard<std::mutex> lock(held.mutex);
            held.release = true;
            held.changed.notify_all();
        }
        require(held.wait() == 0 && queued.wait() == 0, "ordered queued completion");
        for (unsigned i = 0; i < 31; ++i) require(capacity[i].wait() == 0, "full queue drained");
        require(length == 7, "length output after drain");
        Completion closing;
        require(NANDCloseAsync(&none, Completion::receive, &closing.block) == 0, "close queued before shutdown");
        starlet::nand::stop();
        require(closing.wait() == 0, "shutdown drains completion before caller storage release");
        require(NANDReadAsync(&none, scratch.data(), 1, Completion::receive, &closing.block) == NAND_RESULT_FATAL_ERROR,
                "no queue after shutdown");
    }
    char path[128];
    for (const auto* leaf : {"data/save", "data", "tmp/sys", "tmp"}) {
        std::snprintf(path, sizeof(path), "%s/%s", root, leaf);
        if (!std::strcmp(leaf, "data/save")) require(unlink(path) == 0, "remove owned fixture file");
        else require(rmdir(path) == 0, "remove owned fixture subdir");
    }
    require(rmdir(root) == 0, "remove fixture");
    std::puts(
        "NAND completions: callback chaining, seek/EOF, worker ownership, queue bounds, shutdown, write-safe replacement and isolated private paths passed");
}
