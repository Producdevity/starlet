# Starlet

GameCube and Wii compatibility layer for Linux ARM handhelds. The
[README](https://github.com/Producdevity/starlet#readme) explains how to build it and use it in a port.

- [GX model](GX-model.md): GX commands, hardware behavior and its sources
- [GLES renderer](GLES-renderer.md): threads, EFB copies, write-backs, snapshots, drawing, the shader cache
- [OS and GX FIFO](OS-and-GX-FIFO.md): guest threads, interrupts, game memory, crash reports, FIFO, draw sync, VI, EFB peeks
- [SDK services](SDK-services.md): AI, AX diagnostics, DVD, PAD, ARAM, NAND, THP and the compat headers
- [Host services](Host-services.md): SDL audio, controllers and quit
- [Discs and memory cards](Discs-and-memory-cards.md): disc images, first-launch setup and memory cards
- [Aurora integration](Aurora-integration.md): Starlet as the renderer of an Aurora port
- [DSP microcode](DSP-microcode.md): models of the audio DSP's microcode
- [DSP replay](DSP-replay.md): checking a DSP model against Dolphin's DSP LLE
- [Replay traces](Replay-traces.md): checking the decoder and renderer with recorded frames
