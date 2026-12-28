# Aurora bridge

`starlet_backend/` decodes Aurora's GX command stream into Starlet's renderer. Aurora builds it in place from
`AURORA_STARLET_DIR`, after one of these patches:

| Aurora | Patch | GL context |
|---|---|---|
| encounter/aurora `5794daa` (WebGPU) | `aurora-hooks-upstream.patch` | A thread of the bridge |
| encounter/aurora `5179721` (older) | `aurora-hooks-upstream-5179721.patch` | A thread of the bridge |
| encounter/aurora `3227d76` (Dusklight's pin) | `aurora-hooks-upstream-3227d76.patch` | A thread of the bridge |
| bmdhacks/aurora `3fbacee` (GLES fork) | `aurora-hooks-gles-fork.patch` | Aurora's render worker |

Building, game changes, options and logs: [docs/Aurora-integration.md](../../docs/Aurora-integration.md).

- The bridge recognizes the fork by its GL device, `lib/gl/gl_core.hpp`.
- `aurora_commands.hpp` lists every command id and payload size and checks the ids against Aurora's header.
- Bench tools can read each frame back on upstream trees: the bridge calls `aurora_bench_take_capture` and
  `aurora_bench_present` after drawing, if the game defines them.
- If the window cannot be created with a stencil buffer, it is created without one.
