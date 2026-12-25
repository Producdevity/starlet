# DSP replay

`dsp-replay` checks a DSP model against the console's microcode. A port records what the CPU hands the DSP and what its model returns. The
replayer gives the same input to the game's own microcode in Dolphin's DSP LLE interpreter and compares.

## Recording

`starlet::dsp::Recorder` (`include/starlet/dsp/recording.hpp`) takes, in order:

- CPU writes to the DSP mailbox and control register;
- ARAM written by the CPU's DMA;
- main memory, through `main_access`, before the model reads or writes it;
- the model's mails and interrupts.

A step is the model's work between two CPU events. Set `Options::full_reads` while recording, so that the record holds every word the
microcode reads. Recordings contain game data: keep them in `.agents/`, never in git.

| Port | Variable |
|--|--|
| gekko-recomp | `GCRT_DSP_RECORD=FILE` |
| The Wind Waker | `TWW_DSP_RECORD=FILE` |
| Pikmin 2 | `P2_DSP_RECORD=FILE` |
| Super Mario Sunshine | `SMS_DSP_RECORD=FILE` |
| Super Mario Galaxy | `GALAXY_DSP_RECORD=FILE` |
| Resident Evil 4 | `RE4_DSP_RECORD=FILE` |

The memory of a source port is not console memory. Its DSP host keeps a big-endian copy of what the model reads and writes at physical
addresses, and records the boot ROM's upload itself.

## Replaying

```sh
tools/dsp_replay/fetch_dolphin.sh .agents/dolphin
cmake -S . -B build/dsp-replay -G Ninja -DCMAKE_BUILD_TYPE=Release -DSTARLET_TESTS=OFF \
    -DSTARLET_DSP_REPLAY=ON -DDOLPHIN_DIR=$PWD/.agents/dolphin
ninja -C build/dsp-replay dsp-replay
build/dsp-replay/tools/dsp_replay/dsp-replay FILE .agents/dolphin/Data/Sys/GC --verbose 1
```

The ROM is Dolphin's free DSP ROM. The replayer builds Dolphin's interpreter (GPL-2.0-or-later) with `tools/dsp_replay/shim` in place of
Dolphin's logging, memory and timing.

For each step it loads the recorded memory, gives the DSP the CPU's input and runs it until it waits for the next mail or stays in a
loop of at most 16 addresses for 65,536 cycles. Then it compares:

- the mails, in order, and the number of interrupts;
- every byte in the ranges the model touched;
- DSP writes outside those ranges, and reads of memory the record does not hold.

`MATCH` means that all of them are equal. Each step starts from the recorded result, so a difference shows where it begins.
`--dump-steps FILE` writes one line per step, and `--verbose 3` prints each differing word.

Main memory covers physical addresses below 512 MiB. The `Recorder` takes the size a port needs.

## Known limits

- The free ROM's coefficient table is a reproduction. Microcode that reads it can differ from a console.
- Main memory that the DSP writes and the model does not appears as "writes outside the recorded ranges".
- The CPU input is what the game sent in answer to the recorded model. If the model's mails or interrupts differ from the
  microcode's, everything after that step is meaningless.

## Closed loop

gekko-recomp, built with `GC_DSP_LLE=ON`, can run a game on the LLE instead of the model (`GCRT_DSP_LLE=ROM_DIR`), so that the CPU answers
the microcode itself. `GCRT_DSP_COMPARE=FILE` also runs the model on the same input and writes one line per render command with the mails,
interrupts and output words that differ.

## Results

[DSP microcode](DSP-microcode.md#accuracy) lists the compared games. Facts found on the way:

- Early JAudio greets with 0x88881111 and answers each command with 0x80000000 | its handler's address (0x62 + 2 * command), and the
  render command 0x82 with its sub-frame count. Each mail inside a render command starts one 80-sample sub-frame, which raises the
  interrupt after its voices and before its output DMA.
- It prepares a sub-frame, effect ring included, before it waits for that sub-frame's mail.
- The replayer must run Dolphin's analyzer on each upload. Without it every `bloop` runs once.
- Dolphin's DSP starts with the init bit set, and `__OSInitAudioSystem` mails 0x80544348 before the boot ROM's 0x8071FEED.
- In Sunshine's microcode the 64-voice mask always selects voices 0 and 32, because the mailbox's full flag is bit 31 of each mail.
  Their own enable and done words decide.
- Its PCM readers take the end path for a block that needs exactly the remaining samples, because `$ac1.l` still holds the
  accelerator setup's `$ar0`.
