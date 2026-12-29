# SDK services

Ports link these modules instead of the console SDK's units. Each one defines the SDK's C functions over the types in
`starlet/sdk/*.h`. Threads and interrupts are in [OS and GX FIFO](OS-and-GX-FIFO.md), the audio device, controllers and quit in
[Host services](Host-services.md).

## AI (audio DMA)

`starlet::ai` plays the blocks the game programs and raises the interrupt when one ends.

- `AIInitDMA` (guest address) or `starlet::ai::init_dma` (host pointer) copies the block at once. A block is native 16-bit
  stereo, right channel first, 32-byte aligned, and a multiple of 32 bytes up to 0x7FFF * 32. Anything else aborts.
- When a block ends, the DMA plays the one programmed after it and calls the DMA callback on the guest CPU. If none was programmed
  within 12 ms, the last block repeats, as on the console. `stats()` counts completions, waits and repeats.
- By default every block queues its own interrupt, so a game that stalled catches up afterwards. With `latch_interrupts(true)`,
  blocks that end before the guest takes the interrupt raise no other, as on the console. JASystem games need the latch: after a long
  stall their audio thread's queue would overflow and drop the DSP's frame message, and the music would stop for good.
- `AIInit` opens the output. Rate selector 0 is 32028 Hz and 1 is 48043 Hz. Without a device a silent clock takes the blocks, and
  `device_error()` says why.
- `AISetDSPSampleRate` aborts while the DMA runs.
- `set_capture(path)`, before `AIInit`, records the output to a WAV.
- `AIReset` clears the init flag, as in the SDK. The DMA goes on.
- Disc audio streaming is not modelled: starting a stream logs one line and stays silent. `AIRegisterStreamCallback` and the stream
  counter, trigger and rate functions are missing.

## AX (audio diagnostics)

Starlet has no AX calls. The game's own AX or JAudio library builds the command lists, the [DSP model](DSP-microcode.md) renders them
and `starlet::ai` plays the result.

The optional `starlet::ax_diagnostics` (`starlet/ax/diagnostics.hpp`) looks for audio faults. The port feeds it from its DSP host
(`starlet/ax/diagnostics_feed.hpp`). Lines on stderr start with `[audio] t=<seconds since start>`.

- Per voice, when it starts or a finding changes: ratio 0 or above 2.0, invalid or polyphase resampler, addresses outside ARAM, bad
  ADPCM predictor or scale, a looped ADPCM voice with an empty loop context, low-pass filter on, inter-aural delay on. The number of
  lines is limited, and dropped ones are counted.
- Once per second, if not zero: clamped samples in the main mix and the aux returns, voice blocks past their end address, output gaps,
  and blocks the AI repeated.
- `save_audio_clip` writes the last 10 s to `audio-clip-<seconds>.wav` (main L, main R, aux A, aux B at 32 kHz) with a `.txt` of the
  voices, in the folder given to `set_diagnostics_directory`. At most ten clips per run, plus `audio-clip-exit.*` for the reason
  `exit`. `request_audio_clip` does it on another thread.

## DVD

`starlet::dvd` serves the DVD calls from the discs that `starlet::disc` installed.

- `initialize` takes each disc's `sys/` folder and its file roots, in the order to search. A later disc has its own files first, then
  the first disc's (`install_discs`).
- Paths follow the SDK's rules (`FileTable::resolve`). The first disc's FST is copied below the arena's top (`DVDGetFSTLocation`).
- Reads run in order on one thread and complete as interrupts. Bytes past the end of a file read as zero and count in the result.
- The drive is busy until the completion interrupt has run. A status poll that finds it busy waits for the next interrupt, so polling
  loops end.
- `DVDChangeDiskAsync` switches to the requested installed disc. The user never swaps discs.

## PAD

`PADRead` returns what the port published last with `pad::publish`, usually from `starlet::host::to_gamecube`. The values are already in
the console's range, about +-72 for the main stick, +-59 for the C-stick and 0-255 for triggers, with the dead zone applied, so `PADClamp` and
`PADClampCircle` do nothing. Calibration and sampling rate calls succeed without effect.

`PADControlMotor` and `PADControlAllMotors` call the port's `pad::set_motor_hook`, which usually passes the motor to
`starlet::host::Controllers::motor`. Without a hook they do nothing.

## ARAM

`starlet::ar` holds 16 MiB of ARAM and its DMA (AR and ARQ). A transfer copies at once and completes as an interrupt, so
`ARQFlushQueue` has nothing to do. A main-memory address outside game memory panics, and a transfer past the end of ARAM aborts.
`starlet::ar::memory()` gives the DSP model direct access.

## NAND

`starlet::nand` serves the Wii SDK's NAND calls (`starlet/sdk/nand.h`) from a save folder.

- `start(directory, hooks)` takes an existing folder. Relative paths and `/home/...` go to its `data/`, `/tmp/...` to `tmp/`, and
  `/shared2/...` to the folder itself. Other absolute paths return `NAND_RESULT_ACCESS`.
- Paths have at most `NAND_MAX_PATH` characters and eight components. Empty components, `.`, `..`, symbolic links and nonzero NAND
  attributes are refused.
- Closing a writer syncs the file. A move syncs both folders, so writing to `/tmp` and moving the file home replaces a save safely.
- At most sixteen handles, each tied to its `NANDFileInfo`, and 16 MiB per file.
- `NANDCheck` compares with the host's free space and inodes, not with the console's quotas.
- A write-safe open works on a copy in `tmp/sys/`, made through the caller's buffer. `NANDSafeCloseAsync` syncs the copy and renames
  it over the file. Without a safe close the file keeps its old content, and `stop()` or the next `start()` deletes the copy.
  Files from safe opens need the safe close and other files the plain one, else the result is `NAND_RESULT_INVALID`.
- Asynchronous calls run in order on one worker with 32 slots. A command block that is still pending gives `NAND_RESULT_BUSY`.
  Callbacks run on the worker, through `Hooks::complete` if the port gives one. Buffers and blocks must live until then.
- `Hooks::enter` and `leave` surround every section that holds the service's lock, for ports whose threads can be cancelled. Give both
  or neither.
- `stop()` finishes queued requests and closes all handles. No thread may be inside a NAND call, and a completion must not call it.

## THP

`starlet::thp` decodes THP movies from the bytes on the disc. Malformed input throws `starlet::thp::Error`.

- `VideoDecoder::decode` decodes one frame of baseline 4:2:0 JPEG into the I8 Y, U and V tiles that `THPDraw` samples. THP's entropy
  data has no 0xFF00 byte stuffing and no restart markers: a restart interval only aligns the bit stream and resets the DC predictions.
  A frame reaches the planes only when it decoded completely. `frame_size` gives its dimensions.
- `read_header`, `read_components`, `read_video_info`, `read_audio_info` and `read_frame_sizes` read the metadata and check it against
  the file.
- `decode_audio` decodes one record with the SDK's arithmetic, right channel first, interleaved or planar. Mono fills both channels.
- `starlet::thp_sdk` (Linux) adds `THPInit`, `THPVideoDecode` and `THPAudioDecode` for ports that keep the SDK's player. It reports the
  planes it writes, so that texture caches see the new frame, and keeps its tables in host memory.

## Compat and SDK headers

`starlet/sdk/*.h` declare the SDK's types and functions with the console's field order and values, and native pointers. A port
includes them first with `STARLET_SDK_TYPES_ONLY` and asserts that its own types match. Include the NAND header before the
decompilation's, which defines the `NAND_*` constants as macros.

`starlet/compat/*.h` let code written for Metrowerks and Gekko compile on AArch64:

- `big_endian.h`. Resource files stay big-endian in memory, because the GX reads them directly. `BE<T>` has the size and alignment of T
  and converts at every read and write. There are variants for constant tables, pointers and relocated addresses in 32-bit slots, and
  unaligned words.
- `ppc_intrinsics.h`: integer and cache intrinsics (`rlwimi`, `rlwinm`, byte-reversed loads). Cache maintenance does nothing, and `dcbz`
  zeroes 32 bytes.
- `ppc_float.h`: floating-point intrinsics as macros, because glibc declares functions of the same names. `frsqrte` and `fres` return the
  exact value, which the games' Newton steps do not change. `fsel` returns b for a >= 0 (also -0), and c for negative a or NaN.
- `ppc_paired.h`: paired singles with fused multiply-adds, like the hardware. Scalar single-precision instructions write both lanes;
  `fmr` writes only ps0. Quantized loads and stores cover only GQR0 (unscaled f32).
- `gqr.h`: other quantization registers. The load type is in bits 16-18 and its scale in bits 24-29, the store type in bits 0-2 and its
  scale in bits 8-13. Types: 0 f32, 4 u8, 5 u16, 6 s8, 7 s16. Scales are signed 6-bit powers of two. Stores clamp and truncate.
- `gx_fifo.h`: the write-gather pipe, see [OS and GX FIFO](OS-and-GX-FIFO.md#write-gather-pipe-and-fifo).
