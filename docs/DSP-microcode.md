# DSP microcode

`starlet::dsp` (`include/starlet/dsp/microcode.hpp`) does the work of the audio DSP's microcode on the CPU. The port's DSP device
takes the boot ROM's upload, hashes the IRAM image with `microcode_hash` and gets a model from `create_microcode`. After that it passes the
CPU's mails to `Microcode::mail` in order. The model answers through `Host` with mails, interrupts and DMA. It builds on every host.

| Microcode | IRAM hash | Model |
|--|--|--|
| Early JAudio, Luigi's Mansion (GLME01, 6112 bytes) | `64d75375` | `src/dsp/jaudio_early.cpp` |
| Early JAudio, Animal Crossing (GAFE01, 6656 bytes) | `c94d7207` | `src/dsp/jaudio_early.cpp` |
| JASystem, Super Mario Sunshine (GMSE01, 7392 bytes) | `9a483303` | `src/dsp/jasystem.cpp` |
| Later JASystem, The Wind Waker (GZLE01, 7456 bytes) | `b7f560f5` | `src/dsp/jasystem_later.cpp` |
| Later JASystem, Pikmin 2 (GPVE01, 7456 bytes) | `7d3da25c` | `src/dsp/jasystem_later.cpp` |
| Later JASystem, Twilight Princess (GZ2E01, 7936 bytes) | `395266e1` | `src/dsp/jasystem_later.cpp` |
| Later JASystem, Super Mario Galaxy (RMGE01, 7936 bytes) | `3591f8b3` | `src/dsp/jasystem_later.cpp` |
| The SDK's AX library, Resident Evil 4 (GRBE08, 7936 bytes) | `3ea5d488` | `src/dsp/ax.cpp` |
| Early AX, as MusyX uploads it, Mario Party 4 (GMPE01, 6624 bytes) | `64bc6168` | `src/dsp/ax.cpp` |

The JAudio models share `src/dsp/jaudio_dsp.cpp`, which keeps the microcode's data memory and arithmetic. The AX model also uses the
mixing routines and coefficients of the free DSP ROM (`include/starlet/dsp/coef_rom.hpp`).

## Host contract

- `send_mail` and `raise_interrupt` run on the thread that delivers the CPU's mails, except that the later JASystem and Wii AX
  models send mails from their render thread.
- `post_interrupt` runs on the render thread. The host raises the interrupt on the CPU side.
- `read_main` and `write_main` do every DMA with main memory, also on the render thread. They get the address the microcode uses and
  what the words hold (`DmaData`). By default they take `address & 0x01FFFFFF` as physical and use big-endian `main_memory` and
  `dma_from_dsp`. A port with these structures in host byte order overrides both.
- `main_memory` returns big-endian bytes, or nullptr outside RAM.
- `aram` returns `kAramBytes` (16 MiB), valid for the model's lifetime.
- `log` can run on any thread.

Models render on a thread of their own, parallel to the CPU as on the console:

| Model | Render thread |
|--|--|
| Early JAudio | Renders each sub-frame |
| JASystem | Renders the bus side of each block, at least one block behind |
| Later JASystem | Runs the whole protocol. `SCHED_BATCH` on Linux, so that it does not preempt the guest |
| Wii AX | Renders each list and sends the end-of-list mail. `SCHED_BATCH` too |
| GameCube AX | None: a list is rendered when its address arrives |

- `Options::render_inline` keeps all work on the mail thread. [Recording](DSP-replay.md), comparisons with Dolphin's LLE and
  deterministic runs need it.
- `Options::full_reads` reads every word the microcode reads, for a recorder or a host that inspects data memory at `checkpoint`.
- Destroying a model waits for its render thread.

## Accuracy

The models follow the microcode as Dolphin's DSP LLE runs it. All mails, interrupts and compared memory were equal in these runs,
except as noted:

| Game | Compared | Length |
|--|--|--|
| Luigi's Mansion | closed loop, boot to title | 45 s |
| Animal Crossing | closed loop, 5 voices | 8 s |
| Super Mario Sunshine | closed loop from boot | 120 s |
| Twilight Princess | closed loop from boot. 14 interrupts came one to three frames later in the LLE | 150 s |
| The Wind Waker | recording, boot to Outset | 330 s |
| Pikmin 2 | recording, boot into play | 200 s |
| Super Mario Galaxy | recording, boot to Peach's Castle Garden | 185 s |
| Resident Evil 4 | recordings of the village and of a door load with a game over; also 10,000 random command lists | 320 s |
| Mario Party 4 | closed loop without voices, 30 s; voices with 10,000 random lists | 30 s |

[DSP replay](DSP-replay.md) describes both methods. `tests/dsp` checks the protocols and compares the output of a synthetic workload with a
fixed hash in both render modes.
