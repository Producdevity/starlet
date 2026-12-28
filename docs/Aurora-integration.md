# Aurora integration

Starlet can replace the renderer of an Aurora port. Aurora keeps the window, input and audio. Starlet decodes the GX FIFO and
draws it with OpenGL ES 3.1. `AURORA_RENDERER=starlet` selects it at run time.

The code is in [`integrations/aurora/`](https://github.com/Producdevity/starlet/tree/master/integrations/aurora): the bridge
(`starlet_backend/`) and one Aurora patch per tree.

## Aurora trees

| Aurora | Patch | Overlays under Starlet |
|---|---|---|
| encounter/aurora `5794daa` (WebGPU) | `aurora-hooks-upstream.patch` | RmlUi, drawn by Starlet |
| encounter/aurora `5179721` (older) | `aurora-hooks-upstream-5179721.patch` | RmlUi, drawn by Starlet |
| encounter/aurora `3227d76` (Dusklight's pin) | `aurora-hooks-upstream-3227d76.patch` | RmlUi, drawn by Starlet; ImGui runs but draws nothing |
| bmdhacks/aurora `3fbacee` (OpenGL ES fork, Dusklight) | `aurora-hooks-gles-fork.patch` | RmlUi and ImGui keep working |

For another upstream revision, apply the patch by hand. The bridge detects the tree from its headers. `aurora_commands.hpp`
checks every command id against the header with `static_assert`, so a renumbered command fails the build.

## Requirements

- OpenGL ES 3.1
- An EFB of at most 640x528 with an even height
- CMake 3.21, C++17, and `GLES3/gl31.h` and `libGLESv2` in the sysroot
- A Starlet revision that has a patch for your tree

## Build: upstream Aurora

```sh
git submodule add https://github.com/Producdevity/starlet extern/starlet
git -C extern/starlet checkout <commit>
git submodule update --init --recursive extern/starlet
git -C extern/aurora am "$PWD/extern/starlet/integrations/aurora/aurora-hooks-upstream.patch"
cmake -S . -B build -DAURORA_STARLET_DIR="$PWD/extern/starlet" -DSTARLET_HOST=OFF
```

- Without `AURORA_STARLET_DIR` the hooks are empty and Aurora builds as before.
- Update the bridge and Starlet together.
- Dawn stays linked but is never started. If the target's libstdc++ is older than the one Dawn's prebuilt library needs, build
  Dawn from source.
- If the game has shared modules, do not link the executable with `-Wl,--exclude-libs,ALL`: each module would then carry its own
  copy of Aurora.

### Aurora hooks (upstream)

Every change except the two for the LOD bias is active only when `starlet_backend::enabled()` is true.

| Location | Change |
|---|---|
| `cmake/aurora_gx.cmake` | Adds the bridge and `starlet::gx_gles`, or the stubs in `lib/starlet_stub` |
| `lib/window.cpp` | Opens the window with `SDL_WINDOW_OPENGL` and ES 3.1 attributes, without a WebGPU surface |
| `lib/window.cpp`, `set_frame_buffer_scale` | Passes the scale to the bridge (`3227d76`; see Half resolution) |
| `lib/aurora.cpp`, init | Skips Dawn, `gfx::initialize`, the render worker and ImGui |
| `lib/rmlui.cpp`, `initialize` | Uses the bridge's RmlUi render interface |
| `lib/aurora.cpp`, `end_frame()` | Updates and records RmlUi (`rmlui::record_starlet_frame()`), drains the FIFO, calls `starlet_backend::end_frame()`, presents and returns |
| `lib/gx/fifo.cpp`, `drain()` | `starlet_backend::process()` replaces Aurora's command processor |
| `lib/aurora.cpp`, shutdown | Calls `starlet_backend::shutdown()` first |
| `lib/imgui.cpp`, `process_event` | Returns when there is no ImGui context (`5179721`) |
| `GXTexture.cpp`, `emit_loaded_texobj_metadata` | `texture_data()` copies textures the game wrote this frame |
| `GXDispList.cpp`, `GXCallDisplayList` | `note_display_list()` names unchanged lists, which Starlet then does not hash |
| `GXFrameBuffer.cpp`, `GXSetCopyFilter` | Writes BP `0x01`-`0x04` and `0x53`/`0x54` like the SDK. Aurora's function is empty, and zero coefficients make copies black. |
| `GXTransform.cpp` | Uses the hardware's viewport bias of 342 instead of 340 |
| `GXCull.cpp`, `GXSetScissorBoxOffset` | Writes the console's value. Aurora subtracts 342 where the SDK adds it. |
| `GXTexture.cpp`, `GXInitTexObjLOD` and `GXInitTexObjLODBias` | Keeps a negative LOD bias inside its 8 bits (`3227d76`, `5179721`; fixed upstream in `26371ce`) |
| `GDTexture.cpp`, `GDSetTexLookupMode` | The same for a negative LOD bias in display lists the game builds |
| `GXAurora.h`, `GXAurora.cpp` | `AuroraConsoleEfb()` returns `enabled()` (see Game changes) |
| `GXGeometry.cpp`, `GXTexture.cpp`, `GXCopyTex` | Report the arrays, textures, palettes and copy destinations a command names (see Decode thread) |
| `GXExtra.cpp`, `GXDestroyCopyTex` | Reports the destination of a destroyed copy (see Decode thread) |
| `GXVert.cpp`, `GXCmd1u64` | Reports array commands the game writes itself, as J3D does (`3227d76`) |
| `dvd.cpp`, `AR.cpp` | Report finished disc and ARAM reads as writes, only with the decode thread (`3227d76`) |
| `THPDec.cpp`, `THPVideoDecode` | Reports the planes it writes (`3227d76`) |
| `lib/gx/dl.cpp`, `optimize` | Returns nullopt, so Starlet gets the original display lists |

- The bridge creates the GL context on the main thread. A thread of the bridge then owns it, draws and swaps.
- `AURORA_STARLET_VSYNC=1` sets swap interval 1. The default is 0.
- There is no texture replacement and no ImGui. Code that calls ImGui, also from RmlUi screens, must check
  `ImGui::GetCurrentContext()` first. On `3227d76` the context exists, so no check is needed, but its windows are not drawn.
- On `3227d76`, `aurora_get_available_backends()` lists only OpenGL ES.

### RmlUi under Starlet

This needs an Aurora build with `AURORA_ENABLE_RMLUI`. RmlUi renders on the main thread into a recording, and the GL thread draws
it over the game's frame.

`AURORA_STARLET_UI_EFFECTS=0` turns off layers, filters and clip masks:

| RmlUi feature | Effects on (default) | `AURORA_STARLET_UI_EFFECTS=0` |
|---|---|---|
| Geometry, textures, fonts, transforms, scissor | Drawn | Drawn |
| Linear, radial and conic gradients | Drawn | Drawn |
| `box-shadow` | Drawn, blurred | Drawn with a hard edge |
| `opacity` and `brightness` filters | Applied to the whole layer | Applied to each draw, so overlapping children show through each other |
| `blur`, `drop-shadow`, `contrast`, `invert`, `grayscale`, `sepia`, `hue-rotate`, `saturate` | Drawn | Ignored |
| `backdrop-filter` | Drawn | `opacity` and `brightness` scale everything drawn before the element; others ignored |
| Clip masks (`border-radius` with `overflow: hidden`, `clip-path`) | Stencil, or rectangles if the window has no stencil buffer | Rectangles |
| `mask-image` | Drawn | Not applied; the mask image is drawn as content |
| Aurora's `glass` filter, other shaders | Not drawn; named in the log | Not drawn |
| Blend modes | Normal, and replace for RmlUi's own layer copies | Normal |

- Layers are RGBA8 targets of the UI's size, freed when the UI is hidden or after about 600 frames without layers. At most two
  are kept past their layer per frame. Beyond that, layers render in the window's pass and masks are not applied.
- An effect whose program fails to link is logged once and skipped.
- A settings window with box shadows costs about 0.5 ms more per frame with effects on, and up to 6.3 MB (Mali-G31, r20p0,
  640x480).

## Build: GLES fork

```sh
git -C extern/aurora apply "$PWD/extern/starlet/integrations/aurora/aurora-hooks-gles-fork.patch"
cmake -S . -B build -DAURORA_STARLET_DIR="$PWD/extern/starlet" -DSTARLET_HOST=OFF
```

`aurora_gx` then requires Starlet and builds the bridge from `AURORA_STARLET_DIR`. Aurora's render worker owns the GL context.
The patch has the FIFO, `end_frame()`, shutdown, texture, LOD bias, display list, copy filter, viewport, `AuroraConsoleEfb` and
`optimize` hooks from above, and also:

- presents from the render worker's end-of-frame callback, `present(fbo, w, h)`;
- answers `GXPeekZ` from the latest depth readback that `REQUEST_DEPTH_SNAPSHOT` started (`starlet_backend::peek_depth`);
- subtracts 342 in Aurora's two viewport decoders (`command_processor.cpp`, `regs.cpp`), so that Aurora's own renderer matches
  the new bias.

## Game changes

The patches do not contain these.

Report CPU writes to memory the GPU reads. Without this, textures and vertex arrays that the game rewrites in place stay
stale:

```cpp
extern "C" void aurora_starlet_note_write(const void* pointer, unsigned size);

void DCStoreRange(void* addr, u32 nBytes) { aurora_starlet_note_write(addr, nBytes); }
// Same for DCFlushRange, DCFlushRangeNoSync, DCInvalidateRange, DCStoreRangeNoSync.
```

Aurora `3227d76` defines these functions itself (`lib/dolphin/os/OSCache.cpp`) and its patch reports the writes, so there the
game needs no change.

A game that writes a texture's mode register (BP `0x80`-`0x83`, `0xa0`-`0xa3`) itself must convert the LOD bias through `int`.
Converting a negative float to `u8` is undefined. On AArch64 the sign bits then overwrite the register number, and the texture
mode is lost:

```cpp
(u8)(int)(32.0f * lod_bias)
```

Dusklight has such a write in `J3DGDSetTexLookupMode` (`J3DGD.cpp`). It changes no picture there, because the textures also go
through `GXLoadTexObj`, which writes the register too.

Where PC code replaced a console EFB path, take the console path when `AuroraConsoleEfb()` is true. Under Starlet:

- an offscreen pass (`GXCreateFrameBuffer`) has the size of the EFB, and `GXSetViewportRender` and `GXSetScissorRender` inside it
  use EFB pixels;
- a texture copy has the source's size or half of it, chosen by the `GXSetTexCopyDst` size. Other sizes are dropped and logged;
- a copy to a null pointer (texture ID 0) is a copy of its own, and a texture object with a null data pointer samples it.

## Running

```sh
AURORA_RENDERER=starlet ./game
```

- The log starts with `Starlet draws the GX stream: frame WxH`, or `Starlet renderer failed to start: <reason>`. There is no
  fallback renderer.
- Stats appear every 5 s (`[starlet] per frame:`, `stream per frame:`, `totals:`). `rejected`, `failed_copies` and `unmapped`
  should be 0.
- The shader cache is `<AuroraConfig::cachePath>/starlet/`. Keep it between runs and game updates.
- Programs named in `programs.list`, beside the executable or in the cache directory, are built before the first frame behind a
  progress bar (upstream trees). Others are built in the background, and their draws are skipped until then.
- Upstream Aurora's own renderer has no surface on KMS/DRM or muOS's SDL, so on those handhelds only Starlet works.

### Decode thread

Upstream trees only. By default Starlet decodes a frame's commands on the game thread. `AURORA_STARLET_DECODE_THREAD=1` decodes
them on another thread while the game runs its next tick.

At the end of a frame the game thread copies the arrays, textures and palettes that changed, and the decoder reads only the
copies. The game may then rewrite or free its memory at once. The next frame waits for the decoder. It also starts only when
the frame before last is on the screen, which limits the input delay to two frames.

- It needs memory for the copies: about the size of the arrays and textures in use.
- `[starlet] decode thread per frame:` logs the time to compare the memory, the wait for the decoder and the bytes compared and
  copied. `feed_ms` is then the time of the decode thread.
- A texture that changes without a reported write is found within 16 frames. `unreported writes` in the log counts them.
- If a command names memory that no hook reported, the log says so and the game thread decodes for the rest of the run.
- Display lists are searched for arrays and textures up to their first draw. Name memory before it.
- Memory outside the game's arena is copied when a command names it. Name it again after changing it.
- `AURORA_STARLET_DECODE_THREAD=verify` waits for each decode and prints `mirrored ... differs` when a copy differs from the
  game's memory. Use it to test a port. It is slower than no thread.

### Half resolution

`VISetFrameBufferScale(0.5f)` before the first frame renders the game at half the EFB's width and height
([GLES renderer](GLES-renderer.md#half-resolution)). The log says `Starlet renders the frame at half resolution`. Other scales
keep the full size. RmlUi and the overlay keep the window's resolution.

The hook is in the `3227d76` patch. In other trees, add this to `aurora::window::set_frame_buffer_scale`:

```cpp
starlet_backend::set_frame_buffer_scale(scale);
```

### Testing on a host

An aarch64 build runs in a Linux container with Mesa's llvmpipe, SDL2 and Xvfb.

- Use a 640x480 X window: a larger one changes the frame size.
- Give the container a null ALSA device. Some games do not draw until audio starts.
- To dump frames, wrap `SDL_GL_SwapWindow` with `LD_PRELOAD` and call `glReadPixels`.
- Keep an unstripped build for gdb.

### Overlay (upstream trees)

[sbc-port-overlay](https://github.com/Producdevity/sbc-port-overlay) adds a settings menu and an FPS, load and memory display.
Build with `-DSTARLET_OVERLAY_DIR=<sbc-port-overlay checkout>`.

- `STARLET_OVERLAY_NAME` is the port's name in the menu. `STARLET_OVERLAY_AUTHOR` shows "Port by <author>" for 5 seconds at start and
  on the About tab.
- Settings are in `conf/overlay.ini`, relative to the working directory.
- The overlay gets gamepad events first. While its menu is open, the game does not see them.
- The bridge draws it on the GL thread after the frame. It binds framebuffer 0, `GL_BACK` and texture unit 0 before `spo_frame`,
  which expects them.

### Skipping frames

A port that runs more game ticks than it presents frames calls `aurora_starlet_skip_frame()` after `aurora_begin_frame` in the
tick to skip.

**Without the decode thread** that frame is recorded but not drawn or presented. If it copies or reads the EFB, or fills a segment, it is
drawn after all, because later frames may need the result.

**With the decode thread** the port also calls `aurora_starlet_commands_complete()` in every tick, right before the frame's last
`GXDrawDone`. A skipped frame then only keeps the GX state, palettes and textures up to date. Its draws and copies are dropped, under
two conditions:

- The last drawn frame made the same copies: address, size and format. Later frames then sample copies that are one frame older.
- The frame has not drained before that call. A game may draw a picture once and copy it after a drain in the middle of the frame.

Otherwise the frame costs as much as any other, so it is drawn and presented.

The log's `[starlet] rates:` line counts ticks, presented and skipped frames per second, and skipped frames that were drawn.
`lost_copies` counts dropped copies that no drawn frame had made. It must stay 0; otherwise the second call comes too early.

### Menu options

`aurora_starlet_overlay_option` adds a toggle or a choice to the overlay menu (`backend.hpp`). `on_change` runs at registration with
the saved value and at every change, on the GL thread or the main thread. Pass the value to the game thread there.

## Performance

Dusklight on an RG35XX H (H700, Mali-G31, muOS), 608x448, two runs each with the same frames:

| | Aurora GLES | Starlet |
|---|---|---|
| Attract cutscene, ms/frame | 42.2 | 38.2 |
| Heaviest cutscene section, ms/frame | 53-58 | 38-41 |
| 95 s free run, mean fps | 23.7 | 26.3 |
| 95 s free run, worst 5 s, fps | 17.2 | 21.3 |
| Title scene, ms/frame (limited by the game's CPU shadow code) | 44.5 | 46 |

Upstream Aurora ports on an RG35XX SP (H700, Mali-G31, muOS 2601.0), 640x480, Starlet only:

| Game | Scene | fps |
|---|---|---|
| Animal Crossing (Nookery) | title and K.K. intro, cold shader cache | 60 (min 58.2) |
| Mario Party 4 (partyboard) | logo scene | 40-41 |
| Mario Party 4 (partyboard) | file select | 60 |
| Mario Party 4 (partyboard) | title after returning, about 1300 draws per frame | 31.6 |

Other GPUs and other Aurora games are untested.

## Stream coverage

| Aurora command | Handling |
|---|---|
| BP, CP, XF, draws, inlined display lists | Decoded directly |
| `LOAD_ARRAYBASE` | Mapped to a 32-bit address; honors the little-endian flag |
| `LOAD_TEXOBJ`, `LOAD_TLUT`, `SET_TEX_IMG_PTR` | Mapped; textures over 1024 texels work |
| `LOAD_COPY_SRC`, `LOAD_COPY_DST`, `LOAD_COPY_DEST`, `LOAD_DISP_COPY_SRC` | EFB copy to a GPU texture named by the destination pointer, at full or half size. Other sizes are dropped and logged. The box-filter flag is ignored, as in Aurora. |
| `CLEAR` | GX clear of the rectangle |
| `BEGIN_OFFSCREEN`, `END_OFFSCREEN` | Offscreen pass |
| `DRAW_SIZED`, `DRAW_INDEXED` | Expanded to hardware vertex data |
| `DESTROY_COPY_TEX` | The pointer no longer names the copy. The next texture there is read from memory. |
| `SET_DRAWS_BLOCKING`, `DEBUG_GROUP_*`, `DESTROY_TEXOBJ`, `DESTROY_TLUT` | Consumed |
| `LOAD_VIEWPORT_RENDER`, `LOAD_SCISSOR_RENDER` | Applied in an offscreen pass; elsewhere ignored and logged |
| `LOAD_PROJECTION_FULL` | Ignored; the hardware registers are used |
| `REQUEST_DEPTH_SNAPSHOT` (fork) | Asynchronous depth readback. `GXPeekZ` answers from the latest one, a frame or more late, as in Aurora. |
| Readback commands | Not supported; logged, and the game gets no data |
| `GX2_SET_POLYGON_OFFSET` | Ignored and logged; coplanar decals can flicker |
| Display list call with a host pointer | Ignored |
| Anything else | Logged once, then decoding stops for the run |

### Bridge internals

- Threads. In upstream trees `process()` and `end_frame()` run on the main thread, which makes no GL call. At most two frames wait
  for the GL thread. In the fork, `present(fbo, w, h)` leaves Aurora's GL state cache invalid, and an ownership change clears GL
  errors that Aurora's UI passes can leave.
- Subcommands. `0x38`, `0x3b` and `0x52` differ between trees: the fork and `3227d76` use `0x38` for `REQUEST_DEPTH_SNAPSHOT`,
  `5794daa` for `SET_TEX_IMG_PTR`, and `5179721` has none of them. Each one is compiled in when `GXAurora.h` defines it.
  `STARLET_AURORA_UPSTREAM` is set when the fork's `gl/gl_core.hpp` is missing.
- Addresses. The decoder uses 32-bit GX addresses. The MEM1 arena maps to `[0, 512 MiB)`, the range of GX texture registers; other
  memory gets addresses from a second window. Addresses keep their pointer's alignment modulo 32.
- Palettes. `GX_TLUT0..15` hold up to 256 entries and `GX_BIGTLUT0..3` up to 16384. A palette that BP `0x64` cannot address
  (above 64 MiB or not 32-byte aligned) goes through `Decoder::load_tlut`.
- Write tracking. `aurora_starlet_note_write` advances the generation of 1 KiB blocks and of the arrays and textures it touches.
  Host-order arrays, which PC code writes without reporting, are hashed once per feed.
- Rewritten textures. `texture_data()` copies a texture that was written this frame, so each draw sees it as loaded. Later loads
  reuse the copy until a reported write reaches it; it is also compared with the live bytes every 16 frames. When an EFB copy to
  the same memory comes earlier in the frame, the load is recorded before that copy runs, so the bridge reads the EFB copy when it
  decodes the frame.
- Write epoch. While `HostMemory::write_epoch` is unchanged, the renderer does not check resident geometry again.
- EFB copies. Each destination has its own address range, so copies never write game memory or overlap. Display copies are not
  planned: the frame is presented from the EFB. The EFB is cleared to the copy-clear values when a frame begins, whatever the
  update masks, as in Aurora.
- Offscreen passes. `GXCreateFrameBuffer` stands for `GXSetViewport(0, 0, w, h, 0, 1)` and `GXSetScissor(0, 0, w, h)`.
  `GXRestoreFrameBuffer` restores the frame's values.
- Scissor offset. The fork and `3227d76` have no `GXSetScissorBoxOffset`, so the bridge writes 171 (342 halved) to BP `0x59` at
  the first feed.
- Texture state. Image and TLUT addresses come from `LOAD_TEXOBJ`, because J3D display lists hold console TMEM offsets and
  truncated pointers.

### PC texture formats

| Format | Handling |
|---|---|
| `GX_TF_R8_PC` | Tiled as I8 |
| `GX_TF_RGBA8_PC` | Tiled as GX RGBA8 |
| `GX_TF_BC1_PC` | Converted to CMPR |
| `GX_TF_RG8_PC` | Unsupported and logged; the map keeps its previous texture |
| Any PC format with mipmaps | Unsupported and logged; the map keeps its previous texture |

### EFB copies

Copies stay on the GPU and never write game memory, as in Aurora. The bridge has no support for games that read a copy on the
CPU; `Renderer::write_back` in `include/starlet/gx/gles/renderer.hpp` would be the way to add it. Each readback costs about 1 ms of
GL thread time on Mali.

## Logs

`[starlet-issue] HH:MM:SS frame N: <kind> (<detail>)` reports what can change the picture:

- rejected draws and refused copies;
- unmapped textures, TLUTs or vertex arrays;
- copies at sizes other than full or half;
- viewports and scissors of a render target outside an offscreen pass;
- unsupported readbacks and ignored polygon offsets.

The first line of each kind has the BP, CP and XF state. A kind logs at most 40 lines, and again only after 300 quiet frames. The
total limit is 400.

- `AURORA_STARLET_TRACE=1` adds details of rejected draws, texture loads and copies.
- `STARLET_MERGE=0` turns off draw merging.
- Draws that render wrong are not logged. Compare with `AURORA_RENDERER` unset where a second renderer exists. A frame in one flat
  color with all counters at 0 usually means that the draws miss the scissor or viewport.

Report problems at https://github.com/Producdevity/starlet/issues with:

- the full log;
- the Starlet, Aurora and game revisions;
- the device, driver and GL strings;
- a screenshot with its time;
- the same scene without Starlet, if the tree has another renderer.

## License

Starlet and the bridge are GPL-3.0. A binary that links Starlet, statically or dynamically, is GPL-3.0 as a whole, and
distributing it requires offering its complete source. Compatible project licenses: GPL-3.0, GPL-2.0-or-later, Apache-2.0, MIT,
BSD. Incompatible: GPL-2.0-only, proprietary, non-commercial. Never distribute game data.
