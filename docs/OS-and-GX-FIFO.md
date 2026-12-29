# OS and GX FIFO

Two Linux libraries for ports that keep the game's SDK calls:

- `starlet::os` is the Dolphin OS. The game's calls bind by name to the C functions declared in `starlet/sdk/os.h`.
- `starlet::gx_fifo` has the GX calls that drive hardware (write-gather pipe, FIFO, synchronization, EFB peeks) and the VI.

See also [GX model](GX-model.md), [GLES renderer](GLES-renderer.md) and [SDK services](SDK-services.md) (DVD, PAD, ARAM,
NAND, THP, AI, AX).

A port includes `starlet/sdk/os.h` with `STARLET_SDK_TYPES_ONLY` before its own headers and asserts that the sizes and
offsets of its decompilation's types match.

## Guest threads and fibers

The console has one CPU, so all guest threads (`OSThread`) are fibers on one host thread, `guest-cpu`, the thread that calls
`run_main_thread`. Game code never runs in parallel with game code.

- Scheduling follows OS priority. The main thread starts at priority 16.
- A switch happens inside an OS call, or at a `checkpoint()` with an interrupt pending. Long paths without OS calls, such as
  the GX FIFO, call `checkpoint()`.
- A switch saves errno, caught C++ exceptions, `host_allocation` routing and the profiler's sample id. All other
  thread-local state is shared by all guest threads, so it must not hold a value across an OS call.
- A thread that ends is not unwound. Cancelling the running thread ends it at its next switch.
- Stacks come from the guest stack pool and are at least 1 MiB, since SDL and GL run on them too. The game's own stack memory
  only holds the end mark that games check.
- Under TSan each guest thread is a TSan fiber.
- `OSSetSwitchThreadCallback` runs at each switch between OS threads, with the scheduler held. Interrupt fibers do not count.
- `set_switch_trace` reports every switch. The GX frame trace records them (`starlet/gx_fifo/frame_trace.hpp`).

Rules for guest code and host services:

- Guest code must not hold a host mutex across an OS call: the next guest thread would deadlock on it.
- A host wait inside guest code holds the guest CPU. Disc, card and audio work runs on host threads and completes through
  `raise_interrupt`; synchronous callers sleep with `OSSleepThread`.
- Scheduler containers allocate from the host (`host_allocation_scope`), never from the game's heap.
- The GPU and GL threads never wait for a guest or DMA thread.

## Interrupts

Host threads (timers, disc, audio) queue handlers with `raise_interrupt`. Handlers run in order on the guest CPU with
interrupts disabled.

- The running thread takes them at its next checkpoint or OS call while it has interrupts enabled. A better thread that they
  wake runs first. With no thread running, an interrupt fiber runs them.
- A handler's blocking `OSSendMessage` to a full queue returns at once. The message enters the queue, in order, when a receive
  makes room.
- `wait_for_interrupt` is for game loops that wait for a variable that a handler sets.
- A guest thread that waits for the GPU thread (transfers, `GXDrawDone`, peeks) takes interrupts during the wait.
- A loop without OS calls never takes an interrupt and freezes, unless asynchronous interrupts are on. A gap over about 12 ms
  makes the AI repeat audio.

### Asynchronous interrupts

`enable_async_interrupts` interrupts game code between checkpoints, as the console's CPU does. It works on AArch64 Linux only
and is off under TSan. The port first registers the game's code with `add_guest_code`.

- A watchdog thread (`irq-watchdog`) checks every half threshold (threshold 20 ms by default). When interrupts have been
  pending that long and the guest CPU thread is busy, it sends SIGURG every 2 ms until they are taken.
- The handler takes interrupts only at a safe point: a guest thread with interrupts and the scheduler enabled, outside a
  handler, whose pc, lr and return addresses are all in registered code. Any host function on the stack shows up there, so no
  host lock is held. Elsewhere the next signal tries again.
- Registered code must be built with `-fno-omit-frame-pointer` and hold no host lock between instructions. At most 16
  ranges. A range with Starlet's own code is refused.
- A loop on a variable that the compiler keeps in a register stays stuck. The game must declare it volatile.
- The log says `[os] took interrupts asynchronously in guest thread NAME at PC 0x...` once per address, and `[os] no safe
  point in 1 s ...` with the reason and return addresses when it cannot.
- `guest_thread_preempted()` is true while a guest thread is stopped between two arbitrary instructions, when it may hold game
  memory in registers. A GX flush then submits a copy of the new bytes and leaves the stage in place.

## Alarms and time

- The time base counts 40.5 MHz ticks from boot. The calendar is the host's local time at boot plus those ticks, from the
  year 2000.
- The bus and core clocks are in low memory, where `OS_BUS_CLOCK` and `OS_CORE_CLOCK` read them.
- Alarms fire on the timer thread as interrupts, in order. An alarm cancelled or set again before its handler runs is skipped.
  A periodic alarm first fires at the next `start + n * period`.
- VI retraces run at 60000/1001 Hz. After a long stall they continue from the current time, without a burst.

## Game memory

Every address the game holds must fit in 32 bits: decompilations store pointers in `u32` fields, and GX, DMA and DSP
addresses are 32-bit. A port links without PIE and keeps its image, arena, guest stacks and console regions below 4 GiB.

- Physical address `p` is `window_base + p`: 0x80000000 for a port at the console's addresses, 0 for one that sits low.
- GX copy destinations and TLUT addresses have 21 bits in 32-byte units, so that memory must lie in the first 64 MiB of the
  window.
- The executable keeps its link address. With `window_base` 0x80000000, a static buffer at 0x700000 and the window address
  0x80700000 have the same physical address. Such addresses resolve to the executable, and `set_arena`, `map_fixed` and
  `set_stack_pool` refuse the range they would shadow (`image_alias`).
- `map_fixed` passes an address as a hint and checks the result, because the H700's 4.9 kernels lack `MAP_FIXED_NOREPLACE`.
- Call `set_memory_map` first, then `set_arena`, `map_fixed` and `set_stack_pool`. The port maps the locked cache at
  0xE0000000.
- `new` on a guest thread uses the game's heap after `set_game_heap`, once the game has a current heap. Host code, and guest
  code inside `host_allocation_scope`, uses `malloc`. `delete` goes by address. A full game heap returns null, as on the
  console.
- `DCStoreRange` and `DCFlushRange` report CPU writes. DMA engines call `before_dma_read` or `before_dma_write` first and then
  `report_cpu_write`.
- Not modelled: processor registers read their reset values, memory protection does not trap, floating-point exceptions do
  not trap, and the IPL font has blank glyphs.

## Crash reports

Testers can only send `log.txt`, so the report has to be enough on its own. `starlet/os/crash_report.hpp` is
async-signal-safe.

- `install_fatal_signal_report(program)`, called once early in `main`, handles SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE and
  SIGABRT. It prints the signal, fault address, registers, backtrace, guest thread and build ID, then ends the process with
  the same signal.
- Frames are `module+offset`, with function names from the executable's `.symtab`. Packages keep that table and strip debug
  information.
- If a library such as SDL catches the signal first and raises it again, the report walks past the signal frames to the
  original fault.
- The guest CPU thread has a signal stack, so a stack overflow is reported.
- `brk #0x550b` means that decompiled code reached the end of a function without a return statement
  (`-fsanitize-trap=return`).
- `OSReport` text goes to a ring buffer (`keep_game_message`), and the report ends with its last lines. `set_game_log(true)`
  also prints it.
- `start_profiler` samples threads; guest threads appear as `guest<priority>`. Its variables are `<PREFIX>_PROFILE=<Hz>`,
  `_PROFILE_WALL`, `_PROFILE_THREADS`, `_PROFILE_FROM` and `_FRAME_STATS`.

## Port startup

1. `set_memory_map`, `set_arena` and the stack pool. `initialize_os` then sets the arena bounds, boot info and calendar.
2. Build the renderer and wrap it: `GlesBackend backend(gles_renderer)`.
3. `start_gpu(GpuSetup)`, before the game's `main`, since `GXInit` talks to the GPU thread. An incomplete setup throws
   `std::invalid_argument`.
   - `renderer`, `drawable_size`
   - `efb`: the EFB height, default 456 (Resident Evil 4 and Pikmin 2 use 448)
   - `start` and `stop`: run on the GPU thread, to adopt the GL renderer and start its submission thread
   - `flush_dirty_state`: does what the SDK's `GXFlush` does with the game's state,
     `if (__GXData->dirtyState) __GXSetDirtyState();`
   - `diagnostics`: see below
4. `set_video_presenter(starlet::gx_fifo::present)`.
5. Optional: `start_frame_trace()` before the game starts and `write_frame_trace(path)` at exit.

### What the decompilation provides or leaves out

| SDK unit | What to do |
| --- | --- |
| GXFifo.c, vi.c | Leave out. |
| GXMisc.c | Keep `GXSetMisc`, `GXSetDrawSync`, `GXPixModeSync`, `GXTexModeSync`, `GXCompressZ16`, `GXDecompressZ16`. Patch out the rest. |
| GXInit.c | Keep. Point `__piReg`, `__cpReg`, `__peReg` and `__memReg` at RAM and patch out the write-gather pipe setup (`PPCMtwpar`, HID2). |
| GXDisplayList.c | `GXEndDisplayList` reads the PI wrap bit. Take it from `GXGetFifoStatus(GXGetCPUFifo(), ..., &wrap)` after its `GXFlush`. |
| GXPerf.c | Patch or leave out: it reads hardware counters. |
| GXFrameBuf.c | Keep unchanged. |

Starlet provides:

- GXFifo: `__GXFifoInit`, `__GXSaveCPUFifoAux`, `GXInitFifoBase`, `GXInitFifoPtrs`, `GXInitFifoLimits`, `GXSetCPUFifo`,
  `GXSetGPFifo`, `GXSaveCPUFifo`, `GXSaveGPFifo`, `GXGetCPUFifo`, `GXGetGPFifo`, `GXGetGPStatus`, `GXGetFifoStatus`,
  `GXGetFifoPtrs`, `GXGetFifoBase`, `GXGetFifoSize`, `GXGetFifoLimits`, `GXSetBreakPtCallback`, `GXEnableBreakPt`,
  `GXDisableBreakPt`, `GXSetCurrentGXThread`, `GXGetCurrentGXThread`.
- VI, with progressive `VI_NTSC` retraces: `VIInit`, `VIConfigure`, `VIFlush`, `VISetNextFrameBuffer`, `VIGetNextFrameBuffer`,
  `VIGetCurrentFrameBuffer`, `VISetBlack`, `VIWaitForRetrace`, `VIGetRetraceCount`, `VISetPreRetraceCallback`,
  `VISetPostRetraceCallback`, `VIGetNextField`, `VIGetCurrentLine`, `VIGetTvFormat`, `VIGetDTVStatus`.
- GXMisc: `GXFlush`, `GXResetWriteGatherPipe`, `GXAbortFrame`, `__GXAbort`, `GXReadDrawSync`, `GXSetDrawDone`,
  `GXWaitDrawDone`, `GXDrawDone`, `GXSetDrawSyncCallback`, `GXSetDrawDoneCallback`, `__GXPEInit`, `GXPeekARGB`, `GXPeekZ` and the
  `GXPoke*Mode` functions.

Other functions of those units (`GXGetOverflowCount`, `GXRedirectWriteGatherPipe`, `VIConfigurePan`, `VISet3D`, ...) are
missing, so a call fails to link. `GX_WRITE_*` and `GXWGFifo` come from `starlet/compat/gx_fifo.h`. The SDK's private FIFO
struct must have the field order of `starlet::sdk::GXFifoObjPriv`.

## Write-gather pipe and FIFO

Guest threads write commands through `starlet/compat/gx_fifo.h`. A GPU thread decodes them with `starlet::gx` and hands
draws, copies and presentation to a `Renderer` in command order. The game keeps its own command emitters.

- Staged bytes go to the GPU thread in 64 KiB chunks while the CPU FIFO is linked to the GPU.
- An unlinked CPU FIFO writes to its own memory, big-endian, and wraps at its end like the console's. Pointing the GPU at it
  runs what lies between its read and write pointers.
- `GXGetGPStatus` and `GXGetFifoStatus` do not wait: games call them from alarms, and a wait would delay all other interrupts.
  The FIFO never reaches its watermarks.
- The GPU does not stop at breakpoints. `GXEnableBreakPt` with a callback panics, since its interrupt is not raised.
- `GXPokeARGB` and `GXPokeZ` are missing. A port that writes EFB pixels itself calls `note_efb_poke()` after each write.

### Vertex array byte order

Vertex arrays are big-endian. Arrays that the game fills with native numbers are registered with
`starlet_gx_host_order_array` and released before the memory is reused. Registrations travel in the command stream, so they
apply from that point on.

A port that converts all loaded vertex data to host order sets `GpuSetup::arrays_host_order` and registers the exceptions with
`starlet_gx_big_endian_array`. Textures, TLUTs and display lists are always big-endian.

### Source change detection

The GPU thread keeps a write generation per 4 KiB page, advanced by cache flushes and DMA. A texture's source is hashed only
when its pages changed, and every 16th frame. Host-order arrays have generation 0 (unknown), because native code writes them
without reporting.

## Draw sync

Draw done (BP 0x45) and tokens (BP 0x47/0x48) raise their interrupts on the GPU thread in command order.

- A draw that the renderer refuses is logged once per message and skipped.
- After a command that the decoder refuses, the decoder recovers and keeps its registers. A bad display list ends there and
  the stream goes on after its call. Without a command boundary the rest of the submission is dropped, but its draw done still
  runs. `gpu_failure()` gives the first failure.
- `GXWaitDrawDone` waits for the newest `GXSetDrawDone`. The SDK's flag rises at any draw done, which on the console is always
  the newest one. Here the GPU thread can be frames behind, and the game would free memory that the GPU still reads.
- A token whose callback reads the EFB carries a snapshot. Its interrupt waits for the snapshot's readback (see EFB peeks).

## VI and frame flow

- A 59.94 Hz retrace latches the frame buffer registers and calls the presenter, which queues presentation behind the
  commands written so far. A presenter must not block.
- A display copy ends the frame for draw-sync snapshots, `VIFlush` for peek groups. A game that does not call `VIFlush` once
  per picture calls `end_picture()` instead. JUTVideo, for example, flushes at every retrace.
- `GpuSetup::frame_ahead` or `STARLET_GX_FRAME_AHEAD=1` lets the renderer queue a second frame before the first completes. The GL
  thread waits less, and the picture is one frame later. Off by default.

## EFB peeks

`GXPeekARGB` returns `0xAARRGGBB` and `GXPeekZ` the 24-bit depth, both from the top left. Rows below the frame are readable too.
A peek past x 639 or row 527 is logged and reads 0; hardware behavior is unverified.

By default (`GpuSetup::sync_reads` off) the game does not wait for the GPU, and gets the values from one frame earlier:

- Peeks with no command between them form a group, numbered by its order in the frame.
- The first peek of a group has the GPU thread snapshot the EFB at that point (`Renderer::snapshot_efb_exact`). The group is
  answered from the same group's snapshot of the previous frame, if it began at the same call site.
- These read their own frame and wait: a group that is new, a fifth group in a frame, and every group after `note_efb_poke`.
- A snapshot covers the pixels its group read last time plus 32 pixels on each side. A peek outside it goes through the GPU
  thread.
- Snapshots also answer depth peeks below the frame, once a first one there has waited and until something draws or clears there.
  Color peeks there always wait.

Draw-sync callbacks work the same way, by token value and its order in the frame. The first callback for a token reads the
live EFB. After that every token with that value takes a snapshot for the next frame. When the previous frame has none, the
token's interrupt waits for its own snapshot. After 60 callbacks in a row that read nothing, the token takes no snapshots
until a callback reads the EFB again.

- `GpuSetup::peek_lag` or `STARLET_GX_PEEK_LAG=N` (1 to 3) answers from an older snapshot when the newest one is not read back
  yet, instead of waiting.
- `sync_reads` or `STARLET_GX_SYNC_READS=1` makes every peek exact and waits. It overrides `peek_lag`.
- `request_depth_readback` gives the depth as of the commands written so far without a wait, or `-1` when the backend cannot.

## Copies the CPU reads

A port names memory whose texture copies the game reads on the CPU with `Renderer::write_back`. The bytes arrive in memory up to
about a frame late, in issue order, and before the next copy into the same memory. Draw-done and token interrupts do not wait for
them, which differs from the console.

## Host transfers

`start_gpu` observes `starlet::os::before_dma_read` and `before_dma_write`. A transfer whose range holds a copy that is only on
the GPU (`Renderer::resident_in`) waits for the commands queued before it. A read then gets the copy's bytes; a write drops the
copy. Other transfers do not wait. A write also drops the copies that queued commands still make in its range, once the GPU
thread has run them. Until then such a copy can still write to memory, as on the console.

A game that frees memory and fills it with the CPU can report it with `before_dma_write` when it frees it.

Callers must not hold a lock that the GPU or GL threads take. Work handed to the GPU thread allocates from the host, because the
game's heap can be gone during a transfer.

## Diagnostics

`GpuSetup::diagnostics`:

- `stats`: renderer and decoder counters every 300 retraces. `late` counts peek groups and callbacks answered a frame late.
- `efb_dumps`: the EFB as `<capture_dir>/efb-<retrace>.ppm`. The renderer's GL work must run on the GPU thread.
- `trace_draws` and `trace_from`: draw state on stdout.
