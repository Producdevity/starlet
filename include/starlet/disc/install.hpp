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
// From sha1sum's output.
Manifest parse_manifest(const std::string& text);

// iso also covers .gcm.
namespace formats {
constexpr unsigned rvz = 1, wia = 2, iso = 4, all = rvz | wia | iso;
}

// Throws unless directory holds exactly one accepted image. title is the game's name in the errors.
std::string find_disc_image(const std::string& directory, unsigned accepted, const std::string& title);

struct SupportedDisc {
    std::string id;             // such as "GPVE01"
    std::uint8_t disc = 0;      // 0 is the first disc
    std::uint8_t revision = 0;
    std::string dol_sha1;       // of main.dol, lowercase
    // With a manifest, the extracted gamedata files must match it and it must list nothing else.
    const Manifest* manifest = nullptr;
};

struct Game {
    std::string title;  // as in "this is not <title>: found GPVP01 revision 0"
    std::vector<SupportedDisc> discs;
    // Raising it makes installed copies run setup again.
    unsigned setup = 1;
};

// Checks ID, disc number, revision and main.dol's SHA-1; throws for a disc the game does not list.
SupportedDisc identify_disc(DiscImage&, const Game&);

// What extract writes under gamedata/sys.
namespace sys_files {
constexpr unsigned boot = 1, bi2 = 2, apploader = 4, fst = 8, dol = 16, all = boot | bi2 | apploader | fst | dol;
}

using Progress = std::function<void(std::uint64_t done, std::uint64_t total)>;
// Runs after the gamedata files are written and checked; work holds gamedata/.
using Hook = std::function<void(DiscImage&, const SupportedDisc&, const std::string& work)>;

struct SetupOptions {
    unsigned system_files = sys_files::all;
    Progress progress;
    Hook hook;
    // Directories the hook writes in work, which install publishes beside gamedata.
    std::vector<std::string> outputs;
    // An installed earlier disc's gamedata/files: a file with the same path, size and bytes there is
    // checked against the disc and not written again.
    std::string reference_files;
};

struct Extracted {
    SupportedDisc disc;
    std::uint64_t files = 0, bytes = 0;  // files/ entries and their bytes
};

// Writes work/gamedata/{sys,files} once the disc, its file table and its size have been checked. work must
// not exist; a failed extraction removes it.
Extracted extract(DiscImage&, const std::string& work, const Game&, const SetupOptions& = {});

// Extracts into port/.setup-work, then renames each output and last gamedata into port, replacing earlier
// copies. A failed run removes its partial output and keeps the previous data.
Extracted install(DiscImage&, const std::string& port, const Game&, const SetupOptions& = {});

// All of game.discs, in any order: the first disc goes to port/gamedata, each later disc N to
// port/gamedata/disc<N>/{sys,files}, where files holds only what differs from the first disc's. They are
// published together.
std::vector<Extracted> install_discs(const std::vector<DiscImage*>& images, const std::string& port, const Game&,
                                     const SetupOptions& = {});
// Sorted by name. Throws when there is none.
std::vector<std::string> find_disc_images(const std::string& directory, unsigned accepted, const std::string& title);

// The disc's line in gamedata/.prepared.
std::string prepared_marker(const Game&, const SupportedDisc&);
bool is_prepared(const std::string& port, const Game&);

} // namespace starlet::disc
