# GLES renderer

`GlesRenderer` (`starlet/gx/gles/renderer.hpp`) draws GX state into an OpenGL ES 3.1 EFB and presents it. Its direct
path (`GlesDirect`, `starlet/gx/gles/direct.hpp`) records draws on the owner thread and submits them to the GL thread
in segments. The [GX model](GX-model.md) supplies the decoded state, draws and copy plans.

Build with `STARLET_GLES=ON` and the target's GLES 3.1 headers and library.

## Context and thread ownership

- The frontend owns SDL, the window and the swap. A context must be current on the constructing thread until the
  renderer is destroyed.
- The renderer owns a 640-wide RGBA8/D24 EFB with the height given in `GlesLimits::efb`. Work planned for another layout
  fails.
- Owner thread: records draws, issues copies and lands write-backs. `adopt_thread()` moves ownership to the calling
  thread.
- Submission thread, `start_submission(release, bind, unbind)`: runs all GL work in call order. `stop_submission()`
  submits pending draws and joins; the owner then rebinds the context. Without this thread, GL work runs on the caller.
- Presentation thread, `start_presentation(bind, unbind)`: optional, started before `start_submission`. See below.

### Host GL thread

A port whose own renderer owns the GL context hands Starlet's GL work to that thread:

1. Construct the renderer on the host GL thread, then call `start_submission_on(post)`. The host runs each posted task
   on its GL thread, in order.
2. Call `adopt_thread()` on the thread that records draws.
3. `end_frame()` submits the frame and retires the previous one without presenting.
4. On the GL thread, `present_into(framebuffer, width, height, x, y, w, h)` draws the frame's top-left `width x height`
   pixels into a rectangle of the host's framebuffer (lower-left origin). The host swaps.

Starlet's tasks change GL state, so the host invalidates its own state cache after them.

### Frames in flight

Presentation waits for the previous frame's fence. With `set_frames_in_flight(2)` it waits for the one before that: the
GL thread waits less, and the picture is one frame later. Peeks, readbacks and materialized copies still wait for all
work before them.

On the direct path, a retrace with an unchanged XFB presents nothing, and the caller must not swap.

### Presentation thread

A swap can block until the GPU finishes the frame. With `start_presentation`, a separate thread with its own shared
context draws the window and swaps, so the submission thread can go on with the next frame.

- One frame is in presentation at a time. A frame reaches the screen at most one frame later than without the thread.
- Fences order access to the XFB texture between both threads.
- `present()` is refused and `set_frames_in_flight` has no effect.
- A failure there latches the renderer at the next frame.

## Failure latching

- A validation error before any GL change leaves the renderer usable.
- A failure after a GL change latches. After that only `stats()`, `failed()` and destruction work.
- A failure on the submission thread shows at the owner's next call.

## EFB attachments

- RGB8 and RGBA6 frames are both stored as RGBA8. With exact shading, only a full opaque replacement can switch the
  format without a conversion pass. `DirectShading::fast` never converts: it blends in RGBA8 and does not match GX's bits.
- Constant alpha replaces only the stored alpha.
- Rows below a frame shorter than 528 are a separate target, the strip. Draws and copies across the frame's last row use
  both. The first depth peek into the strip waits and reads all of it. Until something draws or clears there, later depth
  peeks and snapshots answer from that read. Color peeks always read it live.
- Offscreen passes (`begin_offscreen`/`end_offscreen`) swap in an EFB-sized color and depth pair, cleared to
  transparent black and the far plane. The EFB comes back unchanged. Aurora's `GXCreateFrameBuffer` uses this.
- Host bloom (`begin_bloom`/`end_bloom`, fast shading) swaps the color attachment for a black one and keeps depth. The
  end thresholds and blurs it at 160x114 and 80x57 and adds both to the scene. It does not nest with offscreen passes.
- `fill_by_alpha` (fast shading with framebuffer fetch) blends a color over pixels whose alpha exceeds a threshold and
  clears their alpha. It replaces an alpha copy and a full-screen draw.
- A copy that clears the whole EFB invalidates the attachments it does not read, so Mali does not write them back.
- A clear without a format change waits for the next GL task. Run on its own it would be a render pass that Mali stores
  and loads back. A clear still waiting when an offscreen pass ends is dropped.
- Segments that neither test nor write depth use a framebuffer without a depth attachment, so their pass does not load or store
  depth. They stay in a pass with depth that is already open, because the switch would store and load the whole EFB.
  `GlesStats::render_passes` and `pass_switches_avoided` count passes and segments that stayed.
- A clear of the whole EFB runs without a scissor: with one, Mali r20p0 clears with a draw that loads the pass first.

### Half resolution

`GlesLimits::render_divisor = 2` stores the EFB at half its width and height. It needs fast shading.

- Games and plans keep EFB coordinates. `divide_rect` converts rectangles at the GL call and rounds each edge on its own,
  so rectangles that share an edge still meet.
- Texture and XFB copies keep their console size.
- Peeks and snapshots take the game's coordinates and read the rendered pixel that covers them.
- Lines and points are at least one rendered pixel wide.
- Programs, and so `programs.list`, are the same at both sizes.
- Presentation scales to the window. An overlay drawn afterwards keeps the window's resolution.

## Display and texture copies

- Display copies go to a texture per XFB, which presentation samples. XFB memory is not written. Fast shading keeps the
  copy in RGB.
- `copy_texture_resident` keeps a copy on the GPU. Without the direct path it is a plain copy.
- `copy_texture_known` takes a copy whose bytes the caller already computed. Memory gets them at once and nothing is read
  back. When the resident copy at that address already holds them, only the clear runs (`GlesStats::unchanged_copies`).

### GPU residency

A resident copy holds the texels its sample format decodes (`decode_texture_copy`). With fast shading most formats are
framebuffer blits with a target swizzle, without 4, 5 or 6-bit quantization. Memory at the destination is stale until
the copy is materialized.

Lookups of memory that a resident copy covers:

| Lookup | Result |
| --- | --- |
| Same address, format, size, one level, natural stride | Samples the copy. |
| Smaller, same stride | Samples a GPU crop, kept until the copy is replaced. |
| Taller I8 lookup of the copy's width | The copy's rows from the GPU and the rows below from memory (`decode_texture_copy_tail`). The tail is hashed at every lookup. |
| CI8 over an I8 copy or CI4 over an I4 copy, same stride | A GPU pass looks the values up in the palette. The latest four palettes are kept. |
| Any other overlap | Materializes: reads the copy back, waiting for all queued GL work, and stores the encoder's bytes (`store_texture_copy`). |

Crops use a blit because `glCopyTexSubImage2D` on Mali r20p0 waits for the copy's pass: 21 ms per frame in Super Mario
Sunshine's Sirena Beach. `STARLET_GX_SYNC_STATS=1` logs each kind of lookup that still materializes.

`release_resident` drops the copies in a range the GX may no longer write.

### Merged passes

Every render pass has a fixed cost on Mali-G31 r20, so resident copies wait for the next renderer call and share passes
(`GlesStats::merged_copies`):

- Copies of the same rectangle that differ only in their target render in one pass, up to four at a time.
- Same-size blits of different rectangles in the strip share a pass, up to eight at a time, with or without clears. New
  Super Mario Bros. Wii copies 20 tiles a frame this way.
- A copy that clears renders at once, after those queued before it. In the strip, clears follow the last pass, and a copy
  whose source is cleared or whose memory is filled by a queued copy starts a new pass.

### Strip tiles

Some games draw a tile into a strip rectangle, copy it, and reuse the rectangle for the next tile. Mali-G31 r20p0 has
room for about 20 passes in flight, so many tiny passes block the GL thread. With fast shading at full resolution, such
tiles are drawn side by side into a target of their own, in one pass, and their copies share passes too
(`GlesDirectStats::strip_tiles`).

A segment of up to eight draws is a tile when:

- every draw stays inside the first one's scissor, at most half the EFB's width;
- the first draw is an orthographic quad that covers the scissor and replaces color and alpha, with no alpha test or depth
  comparison;
- later draws use depth only if the first one wrote it, and no draw has range-adjusted fog.

The strip gets a tile's pixels at its next use, unless a clear or a newer tile replaces them first. Interpolated colors can
differ by one step.

### Stamps

Some games write to memory without reporting it: recompiled ones, and Resident Evil 4's archive decoder. With
`stamp_resident_copies`, a copy writes a stamp into up to 64 blocks spread over its destination, and is used only while
all of them are intact. Stamping every block cost several milliseconds per frame on the H700.

### Unreported writes

Sources reported unchanged are still compared: geometry every 64th frame, textures every 16th. `unreported_writes()` counts
what these comparisons and the stamps find, by address range. The stats line prints the totals and the eight ranges with the
most writes, as `copy 0x00a3c000+307200 x12`. Lists, arrays and textures count only writes that no report covered. Reports do
not reach texture copies, so `copy` counts every overwritten one, once.

### Overlapping copies

A copy that overlaps part of an older one takes over only those bytes (`covered`). The older copy stays until newer ones
cover all of it. A lookup of its remaining bytes materializes them. Beyond eight older copies the oldest is materialized.
Resident Evil 4 writes its refraction copy and three downsampled ones at the same address.

### Host transfers

ARAM and disc DMA, card reads and writes, THP planes and audio DMA call `starlet::os::before_dma_read` or
`before_dma_write` first. A port with its own DMA calls the renderer's functions of the same names.

- A read materializes the copies it reaches and waits for them.
- A write drops the copies it covers. A copy it covers in part keeps its other bytes.
- `gx_fifo` sends a transfer to the GPU thread only when a resident copy owns a byte of its range (`resident_in`). Other
  transfers do not wait.
- Cache stores and flushes only change page generations: games flush memory that holds valid copies.
- Copies made by the game's CPU are not transfers. Only stamps catch those.

## Write-backs

On the console a copy writes main memory. `GlesRenderer::write_back(token, bytes, on)` names ranges whose copies the
game's CPU reads, such as Super Mario Sunshine's goop maps.

1. The GL thread reads the copy into a pixel buffer behind a fence and maps it once the fence signals.
2. A copier thread copies the texels out. The Miyoo Flip's Mali maps such buffers at about 85 MB/s, too slow for the owner
   thread.
3. `land_write_backs(through, wait)`, on the owner thread, stores the bytes in issue order. It returns true once every
   write-back up to `through` has landed or been dropped.
4. A copy into memory whose earlier copy has not landed lands that one first.

- Each readback costs Mali's GL thread about 1 ms, whatever its size. I8 copies of whole tiles are packed on the GPU into
  their tiled bytes and read back together, 2 ms after the last one or at the next display copy.
- If the game rewrote the memory before the landing, its bytes stay and the copy is dropped.
- A landed copy is still sampled from the GPU. Its memory is compared once a frame, so a CPU write later in the frame is
  seen in the next one.
- `GlesStats::write_backs`, `write_backs_dropped` and `write_back_waits` count landings, drops and waits.

## Snapshots and EFB peeks

- Peeks outside draw-sync callbacks read the live EFB and wait for queued GL work.
- `snapshot_efb` packs depth and color for draw-sync callbacks and reads them back without waiting. It needs the direct
  path.
- One pass writes a snapshot's packed depth and its color to two targets. They are invalidated first, so the pass does not
  load the old ones.
- `GlesDirectLimits::snapshot_scale` is 1, 2 or 4 EFB pixels per sample. 0 means quarter resolution with fast shading and
  full resolution otherwise. Callbacks that test single pixels need 1. `snapshot_efb_exact` always has full resolution.
- A snapshot with an `EfbRegion` reads back only that rectangle. A peek outside it waits and reads the retained snapshot
  (`GlesStats::region_misses`).
- `wait_snapshot` waits for one snapshot's readback, not for GL work queued after it.
- Live depth peeks with no EFB write between them share one readback. `request_depth_readback` gives the same depth
  without waiting.
- Readbacks use `glReadPixels`, except on Panfrost, where Mesa converts it on the CPU after a wait. There a compute pass
  writes the texels into a buffer. On Mali r20p0 that path halved Super Mario Sunshine's frame rate.

## Direct submission

### Recording and segments

`GlesRenderer::draw_direct` reads a draw completely during the decoder callback and records it into a segment, without GL
calls. Uploads, program links and copy targets run before the segment's draws, deletions after them. Object names come from
pools that the GL thread refills.

A segment is submitted at the next EFB access, presentation, idle point or 16 MiB of payload. It uploads its vertices,
indices and uniform blocks with one `glBufferData` each and replays the records, setting only the state that changed.

### Batching and merged draws

- Adjacent records with the same program, state, uniforms, textures and vertex run become one ranged draw.
- A merged draw from the decoder (see [GX model](GX-model.md#merged-primitives)) is one program, one conversion and one
  resident geometry entry.
- A draw whose vertices are all identical is skipped. The SDK's XF flush primitive is one.
- With fast shading, draws of up to 64 vertices are batched when their program reads no object-space input. Positions are
  transformed to eye space on the CPU, and TEV registers and material colors travel per vertex. Batched draws share state and
  uniforms by comparing the register values they read, since games rewrite registers between draws. Resident Evil 4's
  particles, one quad each, depend on this.
- Lines and points always use the batched path (`expand_lines_points`). They ignore the cull mode. Those whose program
  cannot batch are errors.
- `batched_zero_alpha`: when blending with a source factor of source alpha cannot change the EFB for a failing fragment, the
  alpha test writes alpha 0 instead of discarding.
- With fast shading, alpha tests that only ask for a minimum compare once, with `uGxTevAlphaMinimum` (`alpha_test_minimum`).
- With fast shading, a draw is dropped when the TEV registers and constants alone keep its alpha below that minimum
  (`alpha_test_always_fails`), unless it writes depth before the alpha test. Faded-out particles are such draws.
- With fast shading, draws that write no color have no fog.
- `GlesDirectLimits::geometry_min_vertices` (default 8) is the smallest draw kept as resident geometry. Smaller ones stream.

### Fog per vertex

`GlesDirectLimits::vertex_fog` computes the fog factor once per triangle for batched draws whose vertices differ by at most
1/4096 in it, a 16th of a color step (`one_fog`). Billboards qualify, although games round their corners to whole units.
Range adjustment, Z textures, lines, points and other draws keep fog per fragment. It is off by default. A program list
needs these variants too (`batched_vertex_fog`), or smoke appears only once they are built.

### Fog with range adjustment

The range factor depends only on the pixel's column. The renderer computes it once per column for each fog range table and
passes the columns to the shader in a uniform block (`fog_range_columns`).

For the fog types that start at 0 (linear, exponential and exponential squared), these shaders also skip fog up to
`uGxFogStart`. `fog_start` computes that window depth from the fog registers, so that the factor is exactly 0 in every column
up to there. Without range adjustment the branch would cost about as much as it saves.

### Instancing

With fast shading, consecutive draws of the same resident geometry that differ only in position and normal matrix become one
instanced draw, at most 128 instances. `GXInstances` (binding 1) holds six vec4 rows per instance. Programs with emboss
texgens, per-vertex matrices and clustered geometry are drawn one by one.

### Transform uniform blocks

`generate_transform_glsl` reads three blocks:

- `GXMatrices`: only the matrix rows the draw reads, at most 480 bytes. Draws with per-vertex matrix indices get all 64
  position rows and 32 normal rows. Every range is bound at the declared 1,536 bytes, so the segment is padded for the last
  one.
- `GXTransform`: projection, ambient and material colors, lights and latched vectors.
- `GXPost`: post-transform rows, for programs that read them.

A block is recorded only when something the program reads changed. Draws that read normals they do not carry get the ones
latched from the last vertex that had them (`capture_normal`, `decode_normal`).

### State plans and programs

- Programs are found by a hash of the register words, checked word by word. `direct_program_words` runs only on a miss.
- State plans have a cache of 4,096 entries keyed by the registers they read. Raster and texture plans are cached
  separately, so an alpha reference does not replan them.
- Every draw validates its vertices and uniforms. GLSL is generated only for programs not compiled yet.
- A projected coordinate whose Q crosses zero in a visible polygon is an error.

### Guard band and viewport

- `GlesDirectLimits::guard_band`: `GuardBand::reject` refuses a scissor that reaches past the viewport, unless a small draw
  misses the scissor completely. `GuardBand::clip_to_viewport` cuts the scissor to the viewport.
- `GlesDirectLimits::fractional_viewport`: `FractionalViewport::reject` refuses a viewport off the pixel grid.
  `FractionalViewport::round` moves each edge to the nearest pixel, as Dolphin's GLES backend does (hardware unverified).

### Culling

- A draw is dropped when the corners of its bounds are all beyond one clip plane.
- Meshes of at least 1024 triangles also have bounds per 256 triangles.
- Clip-disabled draws and geometry with per-vertex matrices are never culled.
- A culled draw's program is still built, so it is ready when the model comes into view.

### Textures

- Textures are cached by address, image word, levels, palette content and CMPR model. Their source is hashed once per frame,
  or at every use with `verify_textures`, and after `invalidate`.
- Textures used by the current draw are never evicted. Texture bytes, texture count and program count have separate limits,
  which do not include driver memory.
- `draw(state, command, memory)` has its own cache of decoded images, with a CPU budget the size of the texture limits.

### Resident geometry

Converted indexed geometry stays on the GPU and is reused while its FIFO bytes and array spans are unchanged.

- `MemoryReader::source_identity` names a display list and its write generation, so an unchanged list is not read again.
  Without a name, the payload is hashed.
- `MemoryArrayView::generation` says whether an array was written. Unwritten arrays are accepted, and compared byte for byte
  once every 64 frames. An array found changed without a reported write is compared at every use from then on.
- While `MemoryReader::write_epoch` keeps a nonzero value, nothing is checked twice.
- A source whose entries keep going unused is streamed, and tried again after 64 to 2,048 frames.
- New entries get their own buffer. At a frame boundary settled ones are packed into a new arena with one vertex array per
  format, because Mali drivers pay per draw for every live buffer and vertex array. An arena is never written after its first
  draw, which would make the driver copy it.
- Streamed triangles have a CPU cache of converted columns (16 MiB or 4,096 entries), so a moved array converts only what
  changed. `STARLET_VERIFY_STREAM=1` checks it against a fresh conversion.
- Vertex buffer offsets are multiples of 64 bytes: Mali-G31 r20p0 reads wrong attributes for some draws at others.

### Programs: cache, builder and lists

Cache:

- `GlesDirectLimits::program_cache` is a directory with one linked binary per file, named by a hash of the driver strings and
  the GLSL sources (`GlesProgramCache`). Damaged or refused binaries are deleted and rebuilt. Above 4096 entries the oldest are
  removed.
- Once every listed program is built, binaries that no list names are deleted, such as those of an earlier version or another
  driver. `program_lists` must contain the cache directory's own `programs.list`. Nothing is deleted when a list is missing or
  unreadable, a build failed or the preparation was interrupted. `internal/` is left alone.
- The renderer's own programs (copies, tiles, clears, palettes) are in `internal/` below it.
- Binaries are read into memory ahead of use, up to 48 MB. Reading one from an SD card while the game reads its disc can take
  30-170 ms.

Lists:

- With fast shading, every program linked or built during play is appended to `programs.list` in the cache directory
  (`ProgramList`), even if nothing is drawn with it. A list holds register words, not binaries, so it works on other devices
  and with later shader generators.
- `starlet-program-list OUT LIST...` (`cmake --build <build> --target starlet-program-list`) merges recorded lists into one for
  a port to ship, with one entry per distinct program. Keep the recorded lists, since a later shader generator may distinguish
  more programs.

Builder:

- `GlesProgramBuilder` compiles listed programs that the cache lacks on two threads, each with its own EGL context, while the
  port shows progress before the game starts. Compiling beside the running game stalls Mali's GL thread.
- After `build_programs_in_background()`, one low-priority thread builds the rest and the programs found missing. A draw is
  skipped until its program is ready.
- A program still unclaimed after `GlesDirectLimits::unready_link_ms` (default 67) is linked by the GL thread, at most once per
  `unready_link_interval_ms` (default 500). A link takes 76-422 ms on muos_35-h (H700, Mali-G31 r20) beside a busy game.
  Shorter times skip fewer draws and give longer frames: with 50/0, one Pikmin 2 landing linked 43 programs in a single
  5.5 s frame.
- A GL task over 100 ms logs `GL thread: N ms in one task` with its CPU time, page faults, programs, and time in cache files and
  the driver, at most 40 times. Low CPU time with a long `files` time means slow storage.

[Replay traces](Replay-traces.md#cold-program-cache) describes the test of the cache and builder.

### Batch entry (packets)

`draw_batch` draws up to 4096 owned packets synchronously. One invalid packet rejects the whole batch before any GL change.
Batches of 64 or more are planned on up to three threads. Adjacent packets with the same state share a submission of up to 65,535
vertices.

## Stats

- `GlesStats::draws` counts nonempty draws, `submissions` driver draws.
- `GlesStats::peeks` counts all EFB peeks, `live_peeks` and `peek_waits` those that waited, `refused_snapshots` requests without
  a free slot.
- `GlesDirectStats::program_waits` counts programs by how long their draws were skipped (up to 33, 67, 133, 267 ms, longer).
  `fallback_links` and `fallback_link_max_ms` cover the GL thread's own links.
- With a submission thread running, `program_builder()` counters are read without synchronization.
