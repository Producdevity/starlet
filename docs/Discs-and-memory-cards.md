# Discs and memory cards

`starlet::disc` reads the user's own GameCube or Wii disc image, either once at first launch to extract the game into
`gamedata/`, or at run time to serve disc reads. `starlet::card` keeps GameCube memory cards as Dolphin GCI folders. The SDK's
DVD calls are in [SDK services](SDK-services.md).

# Discs

## Images

`open_disc_image(path)` picks a reader by signature, then by extension (`.wia`, `.rvz`, `.iso`, `.gcm`). Readers throw
`DiscError` with a message for the user. `read()` and `read_partition()` can run on several threads at once.

`IsoImage` reads a plain copy. A trimmed copy works while the port reads nothing past its end.

`WiaImage` reads WIA 1.00 and RVZ, as described in Dolphin's `docs/WiaAndRvz.md`:

- It checks the SHA-1s of the header, disc description and partition table, and the file size, so a damaged or incomplete
  copy fails when it is opened.
- Groups can be uncompressed, empty or Zstandard. bzip2, LZMA, LZMA2 and PURGE are refused with the advice to convert the image
  with Dolphin to RVZ, uncompressed or with Zstandard.
- Chunk sizes are powers of two from 32 KiB to 1 MiB (RVZ only), or multiples of 2 MiB up to 64 MiB.
- `JunkGenerator` rebuilds the disc padding that RVZ leaves out: a lagged Fibonacci generator (xor, j = 32, k = 521) seeded with 68
  bytes, restarting every 0x8000 bytes. When seeding, bits 16-23 of each word are replaced by bits 18-25.
- Wii partition data is stored decrypted, 0x7C00 bytes per 0x8000-byte sector, so no Wii key is needed. `read_partition()` reads
  it, `read()` the rest of the disc. `data_partition()` finds the game's partition.
- Reads share one decoded group and one decoder behind a mutex.

`GameVolume` is the game's file system: the whole disc on GameCube, the DATA partition on Wii. Offsets count from `boot.bin`.
`shift()` is the shift that Wii discs apply to stored offsets (2, or 0 on GameCube). `main_dol()` and `fst()` read those files. A
Wii disc as ISO is refused, since its partitions are encrypted; the message asks for RVZ.

## File system table

`FileTable` parses `fst.bin`. It rejects malformed tables: a bad root, more than 65,536 entries, nesting deeper than 64,
directories outside their parent, invalid names, and names in one folder that differ only in case, which a FAT card cannot hold.

- `host_name()` turns a disc file name into one that FAT, exFAT and APFS accept. Bytes outside printable ASCII, each of `"*:<>?\|%`
  and a final `.` or space become `%XX`. Names map back uniquely. `host_path()` joins them; `path()` has the stored names.
- `resolve()` looks a path up like the DVD SDK: ASCII case-insensitive, with `.` and `..`. A `/` at the start of any component
  returns to the root.

## First-launch setup

`install.hpp` is the setup a port runs before the game starts. The port describes its game in a `Game`: the title, the
`SupportedDisc`s (game ID, disc number, revision, SHA-1 of `main.dol`, optional manifest) and a `setup` number. Raise that number
to make installed copies run setup again.

```cpp
using namespace starlet::disc;
const auto manifest = parse_manifest(read_text(manifest_path));
const Game game{"Pikmin 2 (USA)", {{"GPVE01", 0, 0, GPVE01_DOL_SHA1, &manifest}}};
if (is_prepared(port, game)) return;
const auto image = open_disc_image(find_disc_image(gamefiles, formats::all, game.title));
SetupOptions options;
options.progress = [](std::uint64_t done, std::uint64_t total) { /* one stdout line per percent */ };
install(*image, port, game, options);
```

- `find_disc_image(directory, accepted, title)` returns the one image in the folder. The error names an unsupported format (NKit,
  CISO, GCZ, WBFS, WDF, TGC), or tells the user what to copy where.
- `identify_disc` compares the disc's ID, number, revision and `main.dol` with the game's list, before anything is written.
- `extract(image, work, game, options)` checks the file table and the free space, then writes the files below. `work` must not
  exist, and a failed run removes it.
- `install(image, port, game, options)` extracts into `port/.setup-work`, then moves each directory in `SetupOptions::outputs` and
  finally `gamedata` into place. A failed run keeps the previous data. `gamedata/.prepared` holds
  `<ID> revision <n>, setup <n>`, which `is_prepared()` checks.
- `install_discs` installs a game with several discs, in any order. The first goes to `gamedata`, each later disc N to
  `gamedata/disc<N>/{sys,files}` with only the files that differ. `find_disc_images` returns every image in a folder.

| Path under `work/gamedata` | Source in the game volume |
|--|--|
| `sys/boot.bin` | 0x440 bytes at 0 |
| `sys/bi2.bin` | 0x2000 bytes at 0x440 |
| `sys/apploader.img` | 0x2440: the 0x20-byte header plus the code and trailer sizes at 0x14 and 0x18 |
| `sys/fst.bin` | offset and size at 0x424 and 0x428, shifted |
| `sys/main.dol` | offset at 0x420, shifted; ends at its furthest section |
| `files/...` | the FST tree under `host_path()` names |

`SetupOptions`:

- `system_files` selects the `sys/` files (default `sys_files::all`).
- A manifest on the `SupportedDisc` lists a SHA-1 per path in the format of `sha1sum`. Every file must match, and the manifest must
  list nothing else.
- The hook runs last, with the image, the matched disc and `work`, and writes the port's own files beside `gamedata/`.
- Files of an earlier installation that already match the disc are kept.

## Zstandard

`third_party/zstd` is Zstandard v1.5.6 (BSD-3-Clause) as a submodule, because some handheld firmware has no libzstd. Only the
decompressor is built into `starlet_zstd`; the tests also build the compressor.

## Verification status

`tests/disc` builds small GameCube and Wii discs and reads them as ISO, WIA and RVZ. Among real images, uncompressed RVZ copies of
Luigi's Mansion, Super Mario Sunshine and Pikmin 2 (all USA) read the same as the plain discs. No real Wii or Zstandard image has
been tested.

# Memory cards

## Storage

Cards use Dolphin's folders, one per slot and region: `<saves>/USA/Card A`, `<saves>/EUR/Card A`, `<saves>/JAP/Card A`
(`folder_for`). The region comes from the fourth character of the game ID. To move saves to or from Dolphin, copy the files
between this folder and Dolphin's `GC/<region>/Card A`.

- `*.gci` holds one card file: its 64-byte directory entry and its 8 KiB blocks. New files are named
  `<company>-<game>-<file name>.gci`, like Dolphin's.
- `card.txt` holds the card's format time and font encoding. Without a valid one the card counts as newly formatted.

Loading skips, with a log line each: files that are not valid GCIs, a second copy of a file, and files beyond 127 entries or the
card's size.

A write goes to a temporary file, is synced and renamed over the old one, so a power cut leaves one of the two. The temporary name
ends in the CRC-32 of its contents: the next start finishes a complete one and deletes a partial one.

Deleted files move to `removed-<date>-<time>/`, and a format moves all files to `formatted-<date>-<time>/`. Move them back to
restore them.

## Directory entry and card contents

- Entries stay big-endian, as the card stores them. A card has 16 user blocks per megabit, less 5 for the system.
- The default is a Memory Card 251 (16 Mbit). A port can choose 4 to 128 Mbit.
- The card is always formatted. Its ID block follows CARDFormat: a serial made from the slot's flash ID and the format time, the
  size, the encoding and the checksums.
- `Console` holds the console's values: flash ID per slot, counter bias, language, DTV status and font encoding.
  `flash_id_check` gives the check byte that goes with a flash ID in SRAM.

## SDK level

`Card` implements the CARD calls on a `Folder`, with the SDK's results and argument checks. Calls are synchronous and not
thread-safe.

- The boot disc's game owns files with its game and company codes and can write them. Other games' files can be read when they are
  public.
- `mount` gives `ready`, `io_error`, or `encoding` for a card in the other font encoding, which the game then offers to format.
- Reads take multiples of 512 bytes, writes of 8 KiB. A write is on disk when the call returns.
- A new file reads as zeros. On the console it holds whatever its blocks held.
- `format` empties the card and gives it a new serial.

### The SDK's CARD calls on starlet::os

`starlet::card_sdk` (Linux) binds the functions of `starlet/sdk/card.h` for ports on `starlet::os`. The port asserts that its
`CARDFileInfo` and `CARDStat` match.

- `initialize_cards(saves_dir)`, before the game starts, names the saves folder. `CARDInit` inserts a card in slot A and creates it
  if needed. Slot B stays empty. Without a usable folder, slot A is empty and the game runs without saving.
- Requests that move data run in order on one thread (`starlet-card`) and complete as interrupts. Synchronous calls sleep the
  guest thread. Results follow the SDK: `CARD_RESULT_NOCARD` when not mounted, `CARD_RESULT_BUSY` while a request runs.
- `finish_card_writes(timeout)` waits at exit for requests already made, and returns false if some are still running.

## Hardware level

For emulated hardware, such as gekko-recomp's EXI card:

- `Folder::image()` builds a raw card image of the folder. It returns nothing, and logs the files left out, when they do not fit.
- `Folder::store_image()` saves a changed image back. It verifies the image like CARDCheck, saves changed files, and moves deleted
  ones to `removed-<date>-<time>/`. An image that is unformatted, broken or in the middle of an erase changes nothing; store it again
  after the next write.
- `Folder::import_image()` imports a raw image from any console or from Dolphin (`.raw`, `.gcp`). Its files replace files of the same
  name.

### Adopting it in an EXI card model (gekko-recomp)

1. Create a `Folder(folder_for(saves, region, slot), slot, console, size)` per slot. Put `console.flash_id[slot]` and its
   `flash_id_check` into the SRAM model.
2. Take the card's image from `image()`. Pass an existing raw file through `import_image()` once and keep it as a backup.
3. Call `store_image()` where the model wrote its raw file.
