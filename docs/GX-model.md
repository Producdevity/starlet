# GX model

`starlet_gx` decodes GX commands and models the state of the graphics chip. It is C++17 with no GL, SDL or game
dependency. [GLES renderer](GLES-renderer.md) describes the part that draws.

"Hardware unverified" means that no console capture confirms the behavior. "Dolphin" means that the behavior
follows Dolphin's source, which was only read, never copied.

## Sources

- The SDK sources in the Petari decompilation: register definitions (`cp_reg.h`, `xf_mem.h`, `tx_reg.h`, `pe_reg.h`),
  the GX units, and JUTDirectPrint.cpp for the YUV coefficients.
- [GX manual v1.00](https://www.davidgf.net/downloads/gcwii/gx.pdf): sections 4.3-4.6, 7 and Appendix C (vertices and
  display lists), section 11.4 (RGB8 dithering).
- [GX manual v1.03](https://pokeacer.xyz/wii/pdf/GX.pdf): pp103 and 122-127 (Z, blending, dithering), sections 8.9,
  8.10, 9.9, 9.10, 9.12, 10, 11.2, 12.2, 12.5 and Appendix D.
- [Advanced GX](https://pokeacer.xyz/wii/pdf/Advanced_GX.pdf), section 14 (display copy).
- [US 6,636,214 B1](https://patents.google.com/patent/US6636214B1/en) (blend factors) and US 6,980,218 (emboss texgen).

## Decoder and MemoryReader contract

The renderer implements `CommandSink`. The port implements `MemoryReader`, which resolves GX addresses; the decoder
never casts one to a pointer.

- `MemoryReader::copy` returns big-endian GX bytes. Arrays in host byte order need a typed view (`MemoryArrayView`
  with `host_order`) or a conversion.
- A display list must not change while `MemoryReader::copy` reads it.
- Indexed XF loads (CP 0x20, 0x28, 0x30, 0x38) read through `copy_indexed_xf`, which names the array (12 to 15) and
  defaults to `copy`. A port whose CPU writes matrices and lights in host order converts them there.

### Feeding and failure

- `Decoder::feed` takes FIFO or display-list bytes. `write_u8/u16/u32/f32` replace a port's write-gather writes.
- `finish` reports a truncated command at the end of a submission. It does not clear state.
- Errors latch, and completed commands stay applied. `recover` clears the error and drops the unfinished command but
  keeps the registers: a game sends only the state it changed, so a fresh decoder would draw later frames wrong.
- An exception from a callback or an allocation also latches and is rethrown. Its failure message is empty, so
  handling an allocation failure does not allocate.
- Nesting (at most 64), expanded input and commands per feed have limits.
- Every applied BP write reaches the sink, which must reject what it cannot implement. Unsupported opcodes, CP
  addresses, formats and out-of-range transfers are errors.

### Draw callbacks

- State and vertex bytes are valid only during the callback. Read or copy indexed arrays and textures there.
- `components` counts all components of a vertex (nine for NBT). `indices` tells one NBT index from three.
- The renderer handles primitive assembly, conversion and the reserved position index that skips a vertex.

### Current matrix indices

A draw with per-vertex matrix indices leaves its last enabled vertex's indices as the current ones, without changing
the XF registers. Any write of XF 0x1018/0x1019 restores the indices from the written word, even with an unchanged
value. J3D depends on this after skinned shapes.

### Frame layout

`EfbLayout` is the frame a game's render mode draws: 640 wide and `height` of the EFB's 528 rows (456 for Super Mario
Galaxy, 480 for NTSC GameCube modes). Renderers keep the rows below it, which games use for scratch work, in a
separate target. Give every decoder and renderer of a port the same layout.

### TLUT loads

- The BP 0x64 source is bits 0-20 in 32-byte units. A GameCube ignores bits 21-23, which the SDK can leave set. With
  `Limits::wii` all 24 bits count, for palettes in MEM2.
- Palette offsets are relative to TMEM `0x80000`.
- Every load creates immutable blocks and advances the generation of each 512-byte block it touches, even when it
  repeats. A texture cache key needs the generation and format of its palette range.
- Generations belong to one `Decoder`. A renderer that gets a new decoder clears its texture caches or adds its own
  epoch to the keys.

### Merged primitives

With `Limits::merge_primitives`, consecutive quad, triangle, strip and fan commands of one VAT reach the sink as one
`Draw`. Twilight Princess's field goes from about 10,000 primitives a frame to about 200 draws.

- `Draw::runs` has each primitive's opcode, vertex count and first-vertex offset. `vertices` spans all runs, including
  the three-byte header of each later one. `primitive` and `vertex_count` describe the first run; `total_vertices()`
  counts all.
- Merging stops at any other command, a VAT change, a line or point command, an empty primitive, the end of the fed
  bytes and 65535 vertices.
- Enable it only for sinks that read `runs`. `GlesRenderer::draw_direct` does; `capture_vertices` and
  `GlesRenderer::draw` reject merged draws.

### Host texture extents

Image registers hold sizes up to 1024 texels. For larger textures of a PC port (Twilight Princess's joined font pages
are 128x1152), `Decoder::set_texture_extent(map, {width, height})` sets a size up to 8192 per side. It applies while
the image register holds the low ten bits of that size. Coordinates still scale against the register, so they stay
normalized to the whole texture.

### Fast commands

`fast_command` applies the most common commands (NOPs, plain BP and CP writes, XF writes up to 16 words) without the
general path, with the same state, revisions and `bp_write` callbacks. Everything else, and any command that hits a
limit, takes the general path. `Decoder::counts()` reports both.

### Host commands

A PC port's FIFO can carry commands of its own, such as Aurora's opcode 0x50 with host pointers.

- List their opcodes in `Limits::host_opcodes`. `CommandSink::host_command` gets each one with the rest of the fed
  bytes, sets `consumed` to its size and can apply hardware commands with `Decoder::inject`. A host command must arrive
  whole in one `feed`.
- `Limits::filtered_bp` names BP addresses that pass through `CommandSink::filter_bp` first. The sink can change or
  drop the write, or run the operation itself.
- `Limits::dropped_bp` names BP addresses that are ignored without a callback.
- Injected commands skip `host_opcodes` and `filter_bp`. The contents of a display list started by an injected
  `CALL_DL` do not.
- `inject` works between feeds and inside `host_command` and `filter_bp`. Elsewhere, or while a partial command is
  buffered, it fails with `reentrant_call`.

## Vertex loading and capture

- `capture_vertices` copies a draw's geometry: expanded attributes, indices and matrix indices. Absent attributes are
  zero placeholders, which the renderer replaces with the hardware's defaults.
- `append_stream_vertices` writes an interleaved record of only the attributes present (`StreamFormat`), plus
  triangle-list indices. Its values are bit-identical to `capture_vertices`. It also converts merged draws.
- `append_stream_records` does the same for lines and points, without indices. The caller expands them
  (`gx_line_point`). It rejects merged draws and index-disabled vertices.
- Disabled vertices keep zeroed slots. Fully disabled primitives are dropped; partially disabled ones are rejected. A
  failure restores the output vectors.
- Layouts without matrix indices carry none per vertex: the renderer supplies `stream_matrix_latches` as a constant
  attribute. `StreamArraySpans` reports the byte range used of each array, to validate reuse.

## Transform and lighting

- Vertex colors are numbered in the order present: channel 0 reads color 1 when color 0 is absent, and channel 1
  reads color 1 only beside color 0. A channel with no vertex color reads white (Dolphin; hardware unverified).
- A texgen whose source coordinate is absent reads (0, 0, 1, 1) (Dolphin; hardware unverified).
- A draw without normals uses the normal, binormal and tangent of the last vertex that had them
  (`TransformUniforms::latched_normal`).
- Arithmetic is float32 from the GX equations; hardware rounding is unverified. Lighting normalizes normals, texgens
  use them raw. The light sum is truncated to an integer before ambient and clamp. Do not build with fast-math.
- Games leave unused lights enabled with all attenuation coefficients zero; those add nothing. A zero divisor under a
  positive numerator saturates the light, since an infinity times a black light would be NaN. The direction of a light
  without an angle term can be uninitialized and is not read.
- The texgen register has 18 bits and the post-transform register 9. SDK writes can set higher bits, which are ignored.
- Clip-disabled draws still clip against the near and far planes.
- GX depth [-W, 0] becomes GLES [-W, W] with `z' = 2z + w`. The renderer owns viewport, depth range and scissor.
- The vertex shader needs normal vectors with a squared length above 1e-30, attenuation divisors above 1e-20 and finite
  intermediates. The diagnostic validator checks them; the shader does not.
- The vertex stage writes no `gl_PointSize`: on Mali r20 that triples the driver's CPU time per draw.

### Lines and points

GX draws lines and points as screen-aligned quads. `gx_line_point` expands eye-space records into triangles.

- A point covers `size` pixels around its vertex, with the S, T and S+T offsets at its right, lower and lower-right
  corners.
- A line widens by `size` along the screen axis its slope is further from. The side on the positive axis gets the S
  offset.
- BP 0x22 and the per-coordinate enables in BP 0x30 + 2n select the texture offsets.
- Each vertex can have its own position matrix, but not its own texture matrix. Primitives with a vertex on or behind
  the eye plane are dropped.

## TEV

- `fixed8_candidate_v1` is a candidate for the hardware's arithmetic, not verified: nearest rounding with ties toward
  +infinity. The CPU and GLSL versions are both in `src/gx/tev.cpp`.
- Both equations of a stage read their registers before either writes. The last stage's results are the TEV's output,
  whichever registers it wrote.
- A stage that reads a texture with its lookup disabled gets 255 in every component, or 0 when BP genMode enables no
  texture coordinates. The swap table does not apply. This follows Dolphin, whose source marks the second case as
  unverified.
- E0..E7 write the regular or konst bank by BP bit 23. Each bank keeps its own values.
- The fast shader (`fast_shader.hpp`) aims at the same picture, not the same bits: mediump float, hardware filtering
  and LOD, GL blending, no 8-bit rounding or dithering. Values that can leave 0..255 still wrap to their low 8 bits,
  which Super Mario Galaxy uses to cut Mario's eye holes.
- TEV capture rejects bump alpha. Indirect capture handles coordinate offsets.

## Indirect texturing

The register layout follows Petari's `GXBump` and section 10 of the GX manual. The offset arithmetic is hardware
unverified.

- Static matrices have signed 11-bit coefficients and a five-bit exponent. The upper scale bit of the third column
  (bit 23), which the SDK writes for exponents above 14, has no effect (Dolphin).
- Offsets are S17.7: the dot product truncates to seven fractional bits before the exponent, and the sum wraps to signed
  24 bits.
- The 8-bit format takes an optional -128 bias per component. The 5, 4 and 3-bit formats use the low bits with an
  optional +1 bias.
- With the LOD bit (bit 19), the LOD comes from the coordinate before wrapping and offset.
- Wrap modes apply before the offset: modulo 256, 128, 64, 32 or 16 texels, or zero.
- Stages without a matrix, wrapping, feedback or bump alpha are plain lookups, whatever their unused bits hold.
- A stage that selects an indirect stage beyond the enabled count is undefined on the console. Here it adds no offset
  and keeps its wraps.
- An indirect lookup of a coordinate that no texgen makes reads coordinate 0 (Dolphin).
- Feedback, dynamic matrices and bump alpha are errors.

## Texture sampling and formats

- Every captured mip level is uploaded. The exact shader computes the LOD from texel-space derivatives, then applies
  the bias and clamps; GX's quantization is unverified. Anisotropy, bias clamp and different min and mag spatial filters
  are rejected.
- The manuals leave CMPR's rounding and transparent color open, so capture rejects CMPR until the caller picks a model.
  `s3tc_candidate_v1` uses thirds and transparent black. `gx_candidate_v1` uses eighths, and the average endpoint color
  with alpha zero for transparent texels. Neither is hardware-verified.
- SU range bias (bit 16 of registers 0x30-0x3f) is accepted and ignored. It shifts coordinates by whole texture periods
  for the console's fixed-point rasterizer, which GLES does not need. Its effect on clamped coordinates beyond the first
  period is unverified; Dolphin ignores it too.

## Raster

- `capture_raster` holds a draw's viewport, scissor, SU scales, pixel, depth and blend controls, field state and fog.
  Only the scissor is clipped to the EFB, since clipping the viewport would change interpolation.
- The quad offset (BP 0x59) moves pixels to EFB coordinates modulo 2048: pixel e is drawn when `(e + offset) mod 2048`
  is inside the scissor. Galaxy's `MR::drawFullScreenBlur` draws at y - 1584 to reach EFB row 464. A scissor on both
  sides of the wrap is an error.
- A scissor below the frame draws into the strip target, in that target's coordinates. One that crosses the frame's
  last row draws into both. Texture copies inside the strip read the same target.
- `GuardBand`: GX draws outside the viewport up to the scissor, GL does not. `reject` refuses a scissor that reaches
  outside the viewport; `clip_to_viewport` drops those pixels.
- `FractionalViewport`: GL viewports are whole pixels. `reject` refuses others; `round` moves each edge to the nearest
  pixel.
- The GPU sink must check `GL_MAX_VIEWPORT_DIMS`, since drivers clamp silently.
- GX clamps each depth to 24 bits, while GL clamps the whole depth range. A range just past [0, 1] draws the same.
- GX front faces are clockwise on screen. BP cull codes are back 1, front 2, both 3, with the bits swapped from the
  SDK's.
- RGB8 has no alpha plane: alpha update, constant alpha and dithering have no effect there.
- Constant alpha (`GXSetDstAlpha`) replaces only the stored alpha. Color blends with the TEV alpha.
- The exact path rejects fog. The fast path supports it.

### Fog

BP 0xEE..0xF1 hold what GXSetFog writes: A and C as 20-bit floats, B as a 24-bit magnitude over 2^24 with a shift, and
fsel and the projection in 0xF1. 0xF2 is the color. 0xE8 is the range adjustment's center (minus 342) and 0xE9..0xED its
ten 8.8 factors.

With z the window depth, `x = A / (B - z * 2^-shift) - C`, or `A * z - C` for orthographic fog. Depths behind the B plane
are fully fogged. x is clamped to [0, 1], goes through the curve and mixes toward the fog color before blending. Alpha
does not change.

- fsel: 0 none, 2 linear, 4 exp, 5 exp2, 6 reverse exp, 7 reverse exp2. 1 and 3 are rejected.
- Range adjustment scales the A term. Sample i is (i+1)*32 pixels from the center column, where the factor is 1.
- A Z texture's Z replaces the window depth.

Hardware unverified.

## Pixel arithmetic

`capture_pixel` checks the color operation (BP00/41/42/43) and gives a plan and its uniforms. `evaluate_pixel` runs it on
an RGBA8 source, a destination, EFB x/y and whether the color passed its tests. A rejected color or masked channel keeps
the old value.

- RGBA6 destinations are four integers 0..63. RGB8 is three bytes with alpha 255.
- Coordinates are EFB pixels, y down. From the lower-left GLES EFB: `x = floor(gl_FragCoord.x)`,
  `y = height - 1 - floor(gl_FragCoord.y)`.
- Supported: RGB8 and RGBA6 copy, blend and subtract with all eight factors, separate RGB and alpha masks, RGBA6 forced
  alpha, and the sixteen RGB8 logic functions.
- Rejected: logic together with blending, RGBA6 logic, RGB8 alpha effects and dither, RGB565, YUV, multisampling and
  reserved bits.
- The original source alpha stays the blend factor when forced alpha replaces the stored alpha.
- Six-bit dithering, from pp124-127 of manual v1.03:

```
Q6 = (((c - (c >> 6)) << 2) + B[y & 3][x & 3]) >> 4
B = {{0,8,2,10}, {12,4,14,6}, {3,11,1,9}, {15,7,13,5}}
f9 = f + (f >> 7)
```

The manual leaves some rounding open. `PixelPolicy::documented_only` (default) rejects operations that depend on it.
`candidate_v1` uses these rules, hardware unverified, and the snapshot reports which ones it needed:

| Assumption bit | Candidate arithmetic |
| --- | --- |
| `product_ties_up` | Round each product as `(c*f9+128)>>8`, then add and saturate. |
| `destination_msb_expansion` | Expand a stored code as `(q<<2)\|(q>>4)` before blending or subtraction. |
| `alpha_truncation` | Reduce final or forced alpha with `a>>2`; dither never changes alpha. |
| `nondither_rgb_truncation` | Reduce undithered RGB with `c>>2`. |
| `subtract_saturation` | Subtract source from destination in each written component, alpha included, and clamp at zero. |

### Pixel GLSL

`pixel_glsl()` returns the same arithmetic as a GLES 3.1 integer function:

```glsl
uvec4 gx_pixel(uvec4 source, uvec4 destination, ivec2 efb,
              bool color_accepted, uvec4 controls);
```

- `PixelSnapshot::uniforms()` gives the controls (BP41, BP42, format, arithmetic version).
- Include `pixel_glsl_version` in the program's key.
- An RGBA6 code stored as `q/255.0` in RGBA8 needs matching clears, readbacks, copies and presentation.
- GL blending, dithering, sRGB conversion and MSAA must be off.

`starlet_gx_pixel_tests --fixtures PREFIX` writes a compute shader with 4,880 test cases for checking a GPU.

## Depth

`capture_depth` reads BP40/BP43 and the Z texture for a linear Z24 pixel. It rejects reserved bits, compressed and 16-bit
modes, multisampling and Z-freeze.

- Early Z can update depth even when alpha then rejects the color. Late Z needs both to pass. Disabling the comparison
  also disables depth writes. (Manual v1.03, pp103 and 122-123.)
- `evaluate_depth` compares two 24-bit codes and returns whether the color passes, whether depth is written, and the
  resulting code.
- `depth_glsl()` is the same decision in GLSL. Include `depth_glsl_version` in the shader key.

### Z textures

`GXSetZTexture` writes the bias to BP F4 bits 0-23, the type (0 Z8, 1 Z16, 2 Z24X8) to BP F5 bits 0-1 and the op (0
disable, 1 add, 2 replace) to bits 2-3. The Z the depth test receives:

```
Z8:    z = A
Z16:   z = A << 8 | R
Z24X8: z = R << 16 | G << 8 | B
depth = (z + bias + (add ? reference : 0)) & 0xffffff
```

- The texel is the raw lookup of the last active TEV stage, before its swap table. Channels follow Appendix D. Copies to
  Z16 store their bytes reversed and do not work as Z textures (section 8.9), which this mapping reproduces.
- Sums wrap. "Add" uses the reference Z at the center of the 2x2 quad (section 8.10).
- The last stage's texture input is the Z texel (section 9.12), so `capture_tev` rejects a Z texture whose last stage has
  no lookup or also reads the texture.
- An active Z texture makes the depth test late (section 11.2).
- Fragment programs write `gl_FragDepth = depth / 2^24` (`z_texture_glsl`), which disables Mali's early Z for those
  draws. Op, type and the depth-test enable are part of the program; the bias is the `uGxZBias` uniform.

## EFB clear

`plan_efb_clear` replaces a game's full-screen clear quad (constant color, ALWAYS depth compare, far plane) with
`EfbClearBackend::clear_efb`.

- It needs a full viewport, no antialiasing, linear Z24 and progressive output. It keeps the RGB and alpha masks and the
  scissor.
- Fog that a game leaves on mixes the fog color into the clear at the far plane. Range adjustment uses the center column's
  factor.
- RGBA6 uses the dithering and `candidate_v1` reduction above. A dithered clear draws a full-screen shader; any other is
  one GL clear.
- A partial or masked clear that changes the EFB format is rejected.

## EFB format change

A format change keeps the 24 color bits and reads them as three 8-bit or four 6-bit components. A GPU pass converts the
EFB before the next partial clear, draw or copy; a full replacement skips it. Depth is kept.

## Texture copies

`plan_texture_copy` turns the BP copy registers into a `TextureCopy`. `TextureCopyBackend` writes tiled texture bytes to
the destination or keeps the copy on the GPU.

- Sources: RGB8 or RGBA6 color, or D24 depth, at full size or a 2x2 box average.
- Outputs: RGB565, RGB5A3, RGBA8, A8, R8/G8/B8, R4 and video-range I4/I8/IA4/IA8. The depth formats are listed below.
- The SDK selects Z24 only for a depth copy, so a color copy under Z24 is refused.
- The copy uses its own rectangle and row stride, not the scissor.
- A rectangle past the edge of the frame, or of the strip below it, is cut there, as in Dolphin. Pikmin 2's split-screen
  shadows need it. What hardware reads past the EFB is unverified.
- Vertical filter: the seven taps fold into weights for the rows above, at and below (64 is one). Each RGB channel is the
  weighted sum shifted right by six and saturated; alpha is the row's own. Outer rows clamp to the rectangle when its clamp
  bits are set, and always to the EFB. Depth copies filter their three bytes the same way. Rows below the frame are not
  filtered. Half-size copies filter before averaging; hardware order is unverified.
- Copy-clear honors the RGB, alpha and depth masks and the 24-bit Z.

### Copy byte layout

| Tile | Formats | Bytes |
| --- | --- | --- |
| 4x4, two bytes per texel | RGB565, RGB5A3 (copy formats 3, 11, 12 and two-channel RA8/RG8/GB8) | 32 |
| 4x4 | RGBA8: AR plane then GB plane | 64 |
| 8x4, one byte per texel | A8, I8, IA4, R8, G8, B8 (copy formats 1, 2, 7..10) | 32 |

- RA8 stores alpha then red, RG8 green then red, GB8 blue then green. They sample as IA8.
- IA4 has alpha in the high nibble. Intensity uses the display copy's luminance formula. RGB8 copies have opaque alpha.
- RGB5A3 writes opaque RGB5 when the three-bit alpha is 7, otherwise A3RGB4.
- Depth copies take the high, middle and low bytes as red, green and blue. Z8 (format 1 or R8) stores the high byte, G8 and
  B8 the middle and low ones, Z24X8 all three. GX_TF_Z16, which the SDK copies as RG8, stores the middle byte then the high
  one. RGB565, RGB5A3 and A8 depth copies are rejected.
- Half-size copies truncate the average of each 2x2 block. Row padding and unused texels of edge tiles are not written.
- `decode_texture_copy` defines the texels the sample format sees in a copy kept on the GPU. `store_texture_copy` writes
  the bytes the encoder would. `decode_texture_copy_tail` covers an I8 lookup taller than its copy.

## Display copy

`plan_display_copy` turns the BP registers into a `DisplayCopy`; `DisplayCopyBackend::copy_display` writes the XFB. An XFB
can be presented only after a completed copy.

- Supported: RGB8 and RGBA6, no antialiasing, progressive, gamma 1.0 and no vertical scale. Source X and width must be even
  and the row stride a multiple of 32 bytes.
- The seven filter weights fold into previous, current and next row. The GPU applies them, converts to limited-range YUV
  with JUTDirectPrint's coefficients, filters chroma 1:2:1 and packs Y0, U, Y1, V.
- Copy-clear runs after the copy, honors its masks and ignores the scissor.

## Peeks

`GXPeekZ` returns the EFB's D24 value and `GXPeekARGB` its stored color. Both wait for the commands before them. Draw-sync
snapshots answer them without a wait: see [OS and GX FIFO](OS-and-GX-FIFO.md#efb-peeks).

## Renderer boundary

What the renderer relies on from the model:

- `plan_direct_program` and `plan_direct_state` derive the same program and state as `plan_gles_draw`, from decoder
  registers instead of snapshots. `direct_program_words` lists every register bit that can change the program, and equal
  words always give the same program. Cull, scissor, viewport, blend factors, TEV registers, alpha references, matrices and
  images are not in it.
- Fast programs read an LOD bias uniform only for maps whose bias can change the result: on Mali-G31, a bias from a uniform
  adds a compute job to every draw whose uniforms changed.
- The direct path skips three CPU checks: per-vertex transform proofs, the all-offscreen test and the detection of
  full-screen replacements.
- Exact RGBA6 blending needs coherent framebuffer fetch
  ([ARM](https://registry.khronos.org/OpenGL/extensions/ARM/ARM_shader_framebuffer_fetch.txt) or
  [EXT](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_shader_framebuffer_fetch.txt)). Without it, draws that read
  the destination are rejected. GL blending is off for those draws.
- Early Z uses the `early_fragment_tests` qualifier, which makes it part of the program.
- A shader that decides depth itself needs
  [ARM depth fetch](https://registry.khronos.org/OpenGL/extensions/ARM/ARM_shader_framebuffer_fetch_depth_stencil.txt), a GL
  depth comparison of ALWAYS and no `early_fragment_tests`. When early Z passes and alpha fails, it writes the old color,
  because discarding would lose the depth write.
- Depth codes are stored as `code / 16777216.0` and read back as `round(fetched * 16777216.0)`, which round-trips every code
  on the H700's Mali-G31 r20p0. Dividing by 16777215 does not.
