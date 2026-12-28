#pragma once

#include "starlet/disc/image.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace starlet::disc {

// Lowercase SHA-1 by path relative to gamedata ("sys/main.dol", "files/...").
using Manifest = std::map<std::string, std::string>;
Manifest parse_manifest(const std::string& text);

namespace formats {
constexpr unsigned rvz = 1, wia = 2, iso = 4, all = rvz | wia | iso;
}

// Throws unless directory holds exactly one accepted image.
std::string find_disc_image(const std::string& directory, unsigned accepted, const std::string& title);

struct SupportedDisc {
    std::string id;
    std::uint8_t disc = 0;
    std::uint8_t revision = 0;
    std::string dol_sha1;       // of main.dol, lowercase
    // The extracted gamedata files must match it exactly.
    const Manifest* manifest = nullptr;
};

struct Game {
    std::string title;
    std::vector<SupportedDisc> discs;
    // Raising it makes installed copies run setup again.
    unsigned setup = 1;
};

// Throws for a disc that the game does not list.
SupportedDisc identify_disc(DiscImage&, const Game&);

namespace sys_files {
constexpr unsigned boot = 1, bi2 = 2, apploader = 4, fst = 8, dol = 16, all = boot | bi2 | apploader | fst | dol;
}

using Progress = std::function<void(std::uint64_t done, std::uint64_t total)>;
// Runs after the gamedata files are written and checked.
using Hook = std::function<void(DiscImage&, const SupportedDisc&, const std::string& work)>;

struct SetupOptions {
    unsigned system_files = sys_files::all;
    Progress progress;
    Hook hook;
    // Directories the hook writes in work. install() publishes them beside gamedata.
    std::vector<std::string> outputs;
    // An installed earlier disc's gamedata/files. Identical files there are not written again.
    std::string reference_files;
};

struct Extracted {
    SupportedDisc disc;
    std::uint64_t files = 0, bytes = 0;
};

// work must not exist. A failed extraction removes it.
Extracted extract(DiscImage&, const std::string& work, const Game&, const SetupOptions& = {});

// Replaces earlier copies. A failed run keeps the previous data.
Extracted install(DiscImage&, const std::string& port, const Game&, const SetupOptions& = {});

// Needs all of game.discs, in any order. Disc N goes to port/gamedata/disc<N>/, where files/ holds only
// what differs from the first disc.
std::vector<Extracted> install_discs(const std::vector<DiscImage*>& images, const std::string& port, const Game&,
                                     const SetupOptions& = {});
// Sorted by name. Throws when there is none.
std::vector<std::string> find_disc_images(const std::string& directory, unsigned accepted, const std::string& title);

// The disc's line in gamedata/.prepared.
std::string prepared_marker(const Game&, const SupportedDisc&);
bool is_prepared(const std::string& port, const Game&);

} // namespace starlet::disc
