<div align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/starlet-transparent.svg">
    <img src="assets/starlet-light.svg" alt="Starlet" width="640">
  </picture>
</div>
<br/>

Starlet replaces the GameCube and Wii system libraries for games that run natively on Linux ARM
handhelds. It draws the console's graphics with OpenGL ES 3.1 and covers discs, memory cards,
audio, controllers and the operating system calls. Decompilation ports link it directly;
[gekko-recomp](https://github.com/Producdevity/gekko-recomp) uses it for recompiled games.

It targets Mali-class GPUs, the SDL2 that ships with the firmware and devices with 1 GB of RAM.

## Modules

Link only the ones a port needs. All are C++17.

| Target | What it does | Docs |
|--|--|--|
| `starlet::gx` | Decodes GX commands and models the graphics hardware | [GX model](docs/GX-model.md) |
| `starlet::gx_gles` | Draws the GX model with OpenGL ES 3.1 | [GLES renderer](docs/GLES-renderer.md) |
| `starlet::gx_fifo` | Write-gather pipe, FIFO, draw sync and video output | [OS and GX FIFO](docs/OS-and-GX-FIFO.md) |
| `starlet::os` | Threads, interrupts, alarms, time, game memory, crash reports | [OS and GX FIFO](docs/OS-and-GX-FIFO.md) |
| `starlet::disc` | Reads ISO, GCM, WIA and RVZ images and extracts a game on first launch | [Discs and memory cards](docs/Discs-and-memory-cards.md) |
| `starlet::card`, `starlet::card_sdk` | Memory cards as Dolphin GCI folders or card images | [Discs and memory cards](docs/Discs-and-memory-cards.md) |
| `starlet::dsp` | Runs the audio DSP's microcode on the CPU | [DSP microcode](docs/DSP-microcode.md) |
| `starlet::ai`, `starlet::ar`, `starlet::dvd`, `starlet::pad` | The SDK's audio DMA, ARAM, disc and controller calls | [SDK services](docs/SDK-services.md) |
| `starlet::nand`, `starlet::ios`, `starlet::thp_sdk` | Wii storage and IOS devices, THP video | [SDK services](docs/SDK-services.md) |
| `starlet::host` | SDL2 audio and controllers, clean exit on SIGTERM | [Host services](docs/Host-services.md) |

`include/starlet/sdk/` declares the SDK types and calls. `include/starlet/compat/` has the big-endian
field types and Gekko intrinsics that decompiled code needs to compile.

## Ports

| Game | Port |
|--|--|
| Animal Crossing | [ac-linux-arm-port](https://github.com/Producdevity/ac-linux-arm-port) |
| Super Mario Galaxy | [galaxy-linux-arm-port](https://github.com/Producdevity/galaxy-linux-arm-port) |
| Super Mario Sunshine | [sms-linux-arm-port](https://github.com/Producdevity/sms-linux-arm-port) |
| Pikmin 2 | [pikmin2-linux-arm-port](https://github.com/Producdevity/pikmin2-linux-arm-port) |
| Luigi's Mansion | [lm-linux-arm-port](https://github.com/Producdevity/lm-linux-arm-port), on [gekko-recomp](https://github.com/Producdevity/gekko-recomp) |
| The Legend of Zelda: The Wind Waker | [tww-linux-arm-port](https://github.com/Producdevity/tww-linux-arm-port), on [SwitchWaker](https://github.com/centollOS/SwitchWaker) |
| The Legend of Zelda: Twilight Princess | [dusklight-linux-arm-port](https://github.com/Producdevity/dusklight-linux-arm-port), on [Dusklight](https://github.com/bmdhacks/dusklight) |
| Custom Robo | [custo-robot](https://github.com/localhostidiot/custo-robot), on [gekko-recomp](https://github.com/Producdevity/gekko-recomp) |
| Tales of Symphonia | [tales-of-symphonia-recomp](https://github.com/localhostidiot/tales-of-symphonia-recomp), on [gekko-recomp](https://github.com/Producdevity/gekko-recomp) |

## Building

```sh
git submodule update --init third_party/zstd
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build
```

| Option | Effect |
|--|--|
| `STARLET_GLES=ON` | Links the target's `libGLESv2`, for device builds |
| `STARLET_GLES_INCLUDE_DIR` | Where the OpenGL ES 3.1 headers are; the renderer is only built when they are found |
| `STARLET_HOST=OFF` | Leaves out `starlet::host` |
| `STARLET_SDL2_INCLUDE_DIR`, `STARLET_SDL2_LIBRARY` | Where SDL2 is; `starlet::host` is only built when it is found |
| `STARLET_GX_TRACE=ON` | Adds the GX trace recorder to a port. `tools/replay-all.sh` replays the traces, see [Replay traces](docs/Replay-traces.md) |

## Using Starlet in a port

```cmake
set(STARLET_GLES ON)
add_subdirectory(path/to/starlet)
target_link_libraries(port PRIVATE starlet::gx_gles starlet::card starlet::host)
target_link_libraries(port-setup PRIVATE starlet::disc)
```

- Graphics: feed the game's GX commands to a `Decoder` and give it a `MemoryReader` for the memory
  they point to. See [GX model](docs/GX-model.md).
- First launch: describe the supported discs in a `starlet::disc::Game` and call `install()`. See
  [Discs and memory cards](docs/Discs-and-memory-cards.md).
- Audio, controllers and exit: see [Host services](docs/Host-services.md).
- Aurora projects: see [Aurora integration](docs/Aurora-integration.md).

Starlet's tests are only built inside another project when `STARLET_TESTS` is set.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md).

## License

Starlet is licensed under the GNU General Public License, version 3. See
[LICENSE](LICENSE).
