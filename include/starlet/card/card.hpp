#pragma once

// Memory cards stored as Dolphin GCI folders. See docs/Discs-and-memory-cards.md.

#include "starlet/card/format.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace starlet::card {

enum class Region { usa, europe, japan };
// Takes the fourth character of the game ID.
Region region_of(char game_id_region);
// Dolphin's layout: <saves_dir>/<USA|EUR|JAP>/Card A for slot 0, Card B for slot 1.
std::string folder_for(const std::string& saves_dir, Region, int slot);

// One line without a newline. Default: stderr.
using Log = std::function<void(const std::string&)>;

// What the emulated console's SRAM and VI hold; a card's serial is derived from it.
struct Console {
    std::array<std::array<std::uint8_t, 12>, 2> flash_id{};
    std::uint32_t counter_bias = 0;
    std::uint32_t language = 0;
    std::uint32_t vi_dtv = 0;
    Encoding encoding = Encoding::ansi;
};

class Folder {
public:
    struct Stored {
        File file;
        std::string host_name;
    };
    // Creates the folder when missing. ok() is false when it cannot be used.
    Folder(std::string path, int slot, Console console, int size_mbits = 16, Log log = {});
    bool ok() const { return ok_; }
    const std::string& path() const { return path_; }
    int size_mbits() const { return size_mbits_; }
    int slot() const { return slot_; }
    const Console& console() const { return console_; }

    // Reads card.txt. A missing or damaged one is written anew, as a freshly formatted card.
    Result load_identity(Identity&);
    // In name order. Logs and skips files that are not GCIs, duplicates and those that do not fit.
    Result load_files(std::vector<Stored>&);
    // Replaces the file atomically. A new file gets Dolphin's name, numbered when taken.
    Result save(Stored&);
    Result remove(const Stored&);  // Moves the file to removed-<time>/.
    void discard(const Stored&);   // Deletes the file.
    // Moves every GCI to formatted-<time>/ and writes a new identity.
    Result format(Identity&);

    // A formatted card image of the folder, for EXI card models.
    std::vector<std::uint8_t> image();
    // Writes a changed image back; files it no longer has move to removed-<time>/. An image that does
    // not verify leaves the folder unchanged.
    Result store_image(const std::uint8_t* image, std::size_t size);
    // Adds the files of a raw card image formatted on any console, replacing same-named ones. The
    // folder keeps its identity.
    Result import_image(const std::uint8_t* image, std::size_t size);

private:
    Result write_identity(const Identity&);
    Result move_aside(const std::vector<std::string>& names, const char* prefix);
    void report(const std::string&) const;
    std::string path_;
    int slot_, size_mbits_;
    Console console_;
    Log log_;
    bool ok_ = false;
};

// One slot, with the SDK's CARD results and argument checks. Calls are synchronous and not
// thread-safe.
class Card {
public:
    struct FileInfo {
        int file_no = -1;
        std::int32_t offset = 0;
        std::uint16_t block = 0;  // CARDFileInfo::iBlock
    };
    struct Stat {
        char file_name[name_size];
        std::uint32_t length, time;
        char game[4], company[2];
        std::uint8_t banner_format;
        std::uint32_t icon_address;
        std::uint16_t icon_format, icon_speed;
        std::uint32_t comment_address;
        std::uint32_t offset_banner, offset_banner_tlut, offset_icon[8], offset_icon_tlut, offset_data;
    };
    // The boot disc's codes: only its files are writable; other games' public files are readable.
    Card(std::shared_ptr<Folder>, const char game[4], const char company[2]);

    bool present() const { return folder_ && folder_->ok(); }
    int size_mbits() const { return folder_->size_mbits(); }
    bool mounted() const { return mounted_; }

    Result mount();  // ready, encoding or io_error.
    void unmount();
    Result check();  // ready or encoding.
    Result format();
    Result free_blocks(std::int32_t& bytes, std::int32_t& files) const;
    Result serial(std::uint64_t&) const;

    Result open(const char* name, FileInfo&) const;
    Result fast_open(int file_no, FileInfo&) const;
    Result create(const char* name, std::uint32_t size, FileInfo&);
    // offset and length are multiples of 512 for read, of block_size for write.
    Result read(FileInfo&, void* out, std::int32_t length, std::int32_t offset) const;
    Result write(FileInfo&, const void* in, std::int32_t length, std::int32_t offset);
    Result get_status(int file_no, Stat&) const;
    Result set_status(int file_no, const Stat&);
    Result get_attributes(int file_no, std::uint8_t&) const;
    Result set_attributes(int file_no, std::uint8_t);
    Result erase(const char* name);
    Result erase(int file_no);
    Result rename(const char* old_name, const char* new_name);

    // The SDK's UpdateIconOffsets.
    static void icon_offsets(const Entry&, Stat&);

private:
    Result writable(int file_no) const;
    Result readable(int file_no) const;
    Result usable() const;
    Result seek(FileInfo&, std::int32_t length, std::int32_t offset) const;
    Result save_entry(int file_no, Entry, const std::vector<std::uint8_t>* data);
    std::shared_ptr<Folder> folder_;
    char game_[4], company_[2];
    bool mounted_ = false;
    Result verdict_ = no_card;
    Identity identity_;
    struct Held {
        Folder::Stored stored;
        std::vector<std::uint16_t> blocks;  // In file order.
    };
    bool allocate(std::uint16_t length, std::vector<std::uint16_t>& blocks) const;
    std::vector<std::unique_ptr<Held>> files_;  // By file number.
    std::vector<bool> used_;                    // By block number.
};

}
