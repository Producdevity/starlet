# 1. Keep EFB texture copies GPU-resident and materialize them lazily

Date: 2026-11-18

Status: Accepted

## Context
On the console a texture copy writes encoded texels to main memory. Reading the EFB back after every copy stalls the GL
thread on Mali, and most copies are only sampled again on the GPU.

## Decision
On the direct path, texture copies render into GPU textures and memory stays stale. Lookups sample the copy or a crop of it.
Any other overlap, a host DMA read or a release materializes it: a readback followed by the CPU encoder. Write generations,
stamps or expected bytes tell whether a copy is still valid. Copies that a game's CPU reads are declared with `write_back`.

## Consequences
- Memory at a copy's destination is wrong until it is materialized. Every reader must go through `before_dma_read`, a lookup or
  `write_back`.
- Stamps, covered ranges and overlapped copies add state that must stay consistent with memory.
- Without this decision every copy needs a readback and a CPU encode. A readback costs Mali's GL thread about 1 ms, whatever its size
  (GLES-renderer.md, Write-backs).
