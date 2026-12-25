# Replay traces

A GX trace holds a few frames of one game: every decoder call, the callbacks and renderer calls it caused, and all game memory that was
read. `starlet-replay` draws a trace offscreen on Mesa's llvmpipe and hashes each presented frame. `tools/replay-all.sh` replays every
trace and compares the frames with references from a known-good commit, which checks a change against every port without a device.

Traces contain game data. Keep them in `starlet-traces/` beside the Starlet checkout and never commit them.

## Gate for decoder and renderer changes

Before pushing a change to the decoder, the renderer or the program builder, rebase it onto origin/master and run
`tools/replay-all.sh`. Everything must PASS. If a trace changes on purpose, check its diff images and update its reference in the same
push. A full run takes about 1.5 minutes on Apple silicon.

## Check a change

```sh
tools/replay-all.sh            # shader check, then PASS, DIFF, DIVERGED or FAILED per trace
tools/replay-all.sh --shaders  # the shader check alone, in seconds
tools/replay-all.sh --twice    # also replays each trace twice and compares the runs
tools/replay-all.sh --only galaxy-garden
tools/replay-all.sh --cold     # the cold-cache replays alone
tools/replay-all.sh --no-cold  # everything but the cold-cache replays
```

- The shader check builds every program the renderer makes outside draws, and those in the references' `programs.list` and in
  `starlet-traces/programs/*.list`, which are the lists the ports ship.
- DIFF: frames changed. `$STARLET_REPLAY_OUT/<trace>/diff-frame-NNN.png` shows reference, actual and amplified difference.
- DIVERGED: the decoder made other callbacks than in the recording.
- FAILED: the renderer failed, the driver rejected a program, or the trace is unreadable.

The script builds the replayer in the `starlet-replay:bookworm` container (`tools/replay/Dockerfile`).
`starlet-replay TRACE --half --dump DIR` writes pictures at half resolution. There are no references for those.

## Time the decoder

`starlet-replay TRACE --bench PASSES` prints the median milliseconds per frame spent in the decoder and in the renderer's draws, after
three warm-up passes. For meaningful numbers, build it with the port's toolchain and `-mcpu=cortex-a53` and run it on a handheld with
nothing else running.

## Cold program cache

The normal replay builds every program before its draw. `starlet-replay TRACE --cold PROFILE` tests the program builder instead: it starts
with an empty cache and repeats the trace until no draw is skipped, or for `STARLET_REPLAY_COLD_LIMIT` seconds (default 30). A second
renderer then replays the trace on the filled cache and is compared with the references. Because llvmpipe links much faster than Mali,
every link takes 80 ms longer (`--link-delay`).

| Profile (`--profile NAME`) | Settings |
| --- | --- |
| `default` | `GlesDirectLimits` defaults: unready link 67 ms, interval 500 ms, one request worker at nice 10 |
| `waker` | The Wind Waker port: 50 ms, 250 ms, two request workers at normal priority |
| `eager` | 1 ms, interval 0: the GL thread links every queued request it meets |
| `default+half` | `default` with every second program of the trace's `programs.list` built before the first frame |

A cold run fails when:

- a program is still missing at the time limit, or requests are still pending after the last pass;
- the process crashes or makes no progress for 20 s (HUNG);
- the GL thread built every requested program and the workers none;
- the request queue holds a request that is not pending (`queued > pending`);
- a program was compiled twice, a build failed, or the driver rejected a program or a cached binary;
- the counts of a program list do not add up (`listed`, `to_build`, `rejected`, `built`, `finished`);
- the replay on the filled cache skips a draw, loads nothing from the cache or differs from the reference.

## Record a trace

1. Build the port with `-DSTARLET_GX_TRACE=ON`.
2. Run the game with these variables:

   | Variable | Meaning |
   | --- | --- |
   | `STARLET_GX_TRACE` | Output file. Use the device's card, not `/tmp`: traces take hundreds of MB. |
   | `STARLET_GX_TRACE_START` | Presentations to start at, comma-separated; default 0 |
   | `STARLET_GX_TRACE_TRIGGER` | Instead: start a recording each time this file appears. The recorder removes it. |
   | `STARLET_GX_TRACE_FRAMES` | Frames per recording; default 8 |
   | `STARLET_GX_TRACE_NAME` | Port and scene, shown by the replayer |

   Several recordings in one run are numbered: `gx.trace` becomes `gx-1.trace`, `gx-2.trace`. The game runs slower while recording.
3. Compress it: `zstd -19 gx-1.trace -o starlet-traces/<port>-<scene>.trace.zst`.
4. Make its reference at a known-good commit (below), then run `tools/replay-all.sh --twice --only <name>`.

Choose scenes with EFB copies, offscreen passes, indirect textures, fog, Z textures, palettes, filtered or half-size copies, or many
draws.

## Update references

References are the replayer's own frames, because llvmpipe and Mali round differently.

```sh
git switch --detach <known-good commit>
tools/replay-all.sh --update [--only NAME]
```

This writes `<trace>.ref/hashes.txt` with the commit, the frames as PNG and, for fast shading, `programs.list`.

## What a replay does not cover

- The port's own code and threads.
- Write generations and source identities: caches compare contents, except with `--bench`.
- Timing and performance. Write-backs land at once.
- Memory from before the recording: a frame that presents an XFB copied earlier shows stale data.
- Differences between GPUs, and driver bugs.
