# Host services: audio, controllers and quit

`starlet::host` has the SDL2 services of a handheld port: audio output, controllers and the frontend's quit request. It uses the
firmware's SDL2 and never changes volume, mute, mixer, clock or controller settings. It calls only SDL 2.0.9 functions.

## Audio output

`AudioOutput` opens the default device as 16-bit stereo at the port's rate and asks for a 512-frame buffer. Samples go through a
lock-free ring (`audio_ring.hpp`) to SDL's callback. The device plays silence until the ring holds its buffer plus four 5 ms slices.
Later, missing frames play as silence and count in `underruns` and `underrun_frames`.

- `open_pull(rate, pull, context)`: a Starlet thread (`starlet-audio`) pulls 5 ms slices on a steady clock and keeps about four
  slices plus the device buffer queued. The game's DMA then completes evenly even when the device takes 2048 frames at once. No
  pull runs after `close()` returns.
- `open_push(rate, buffer_ms)`: the port's thread calls `write()`. The ring holds `buffer_ms` (default 120). A write that does not
  fit is dropped whole and counts in `dropped_writes` and `dropped_frames`.
  The ring does not follow the device's clock: a port that writes on the host's clock reads `queued()` and corrects its rate.

`late_requests` counts device requests more than 1 7/8 buffers after the previous one, and `late_request_us` the time beyond that. A
double-buffered device then ran dry, or nearly, whatever the ring held.

Without a device, `device_error()` says why, `stats().device` is false, and a silent clock consumes the samples so that the game goes
on. With the firmware's volume at 0, `frames`, `nonzero_samples` and `peak` show whether the game produced sound.

`open_*`, `close` and the destructor allocate host memory. A port with its own `operator new` calls them inside its
host-allocation scope.

For development, `STARLET_AUDIO_PROBE=<file.wav>` records what the device gets (the first 600 s, or
`STARLET_AUDIO_PROBE_SECONDS`) and logs late callbacks, underruns, drops and the ALSA state.

## Controllers

`Controllers(slots, log)` reads the firmware's mappings from `SDL_GAMECONTROLLERCONFIG`. PortMaster launch scripts export
`$sdl_controllerconfig` there after `get_controls`.

- `update()`, on the thread that pumps SDL's events, opens and closes controllers and samples each slot. `state(slot)` returns the
  latest sample on any thread. A removed controller leaves its slot empty until another arrives.
- The log gets `Controller 1: <SDL mapping>`, `Controller 1: removed`, or
  `Controller: none of N joysticks has an SDL mapping: <GUID> <name>, ...`. That GUID is the one to use in a new mapping.
- A `Gamepad` has SDL's 15 buttons by position (`south`, `east`, `west`, `north` are SDL's A, B, X, Y), raw stick axes with y down
  and triggers 0..32767.
- `left_stick_bound` and `right_stick_bound` say whether the mapping has both axes. muOS maps four stick axes on every handheld, so
  a port takes the number of sticks from PortMaster's `ANALOG_STICKS` and lowers it for an unbound stick.

### Rumble

A port passes its guest's explicit motor command to `Controllers::rumble(slot, enabled)` on the SDL event thread. Only the
controller already assigned to that slot is affected; absent and unsupported devices do not vibrate, and a replacement starts
stopped. Repeated starts are coalesced. The host asks SDL for 250 ms of full-strength vibration and renews it every 100 ms while
`update()` runs and the motor is enabled. Stop commands cancel it immediately. `stop_rumble()` is for shutdown, including the
quit watcher; it prevents further starts and attempts to stop every active motor without waiting on a blocked controller lock.

SDL2's duration is serviced by controller updates, not a universal hardware timeout; a stalled process cannot guarantee a
250 ms physical cutoff. Normal disconnect and destruction stop/close the SDL handle, and the Linux evdev driver removes its
force-feedback effect on file close. The guest is responsible for deciding when to start and stop a motor; this host API does
not infer vibration from buttons, sound or graphics.

### GameCube layout

`to_gamecube(pad, mapping)` gives a `GameCubePad` as PADRead reports it: buttons, signed sticks with up positive, triggers 0-255. The
port's `GameCubeMapping` has:

- the `Input`s that press each GameCube button;
- `trigger_threshold`, above which a trigger counts as pressed;
- `trigger_left` and `trigger_right`: the analog value from the axis (`from_axis`), 255 while the button is pressed
  (`full_when_pressed`), or both;
- `main_stick` and `c_stick`, each a `StickResponse`.

A `StickResponse` sets the shape of the dead zone (radial or per axis), its size, whether values rescale from its edge, the raw value
that counts as full, an optional limit to the circle, and the console's value at full. `read_stick` applies it and returns floats;
`stick_value` scales and rounds.

The `gamecube` shape models a real controller behind the SDK's stick clamp. The stick is limited to the circle and scaled to
`gate_radius`, each axis loses `gate_dead_zone` (15), and the result is limited to an octagon with `range` on the axes and
`gate_corner` on the diagonals. Control stick: 87, 72, 40. C-stick: 74, 59, 31. The other fields do not apply to this shape.

`tests/host/pad_tests.cpp` checks these layouts:

| | Pikmin 2 | gekko-recomp |
|--|--|--|
| Face buttons | printed labels: A east, B south, X north, Y west | GameCube positions: A south, B west, X east, Y north |
| L, R | shoulders | L: left shoulder or trigger; R: right trigger |
| Z | either trigger | right shoulder |
| Trigger threshold | 16000 | 24000 |
| Analog L, R | 255 while pressed | trigger axis; L also 255 while pressed |
| Sticks | radial, dead zone 8000, rescaled, 32767 full, main 72, C 59 | axial, dead zone 3932, not rescaled, 32768 full, 100 |

Super Mario Galaxy maps the `Gamepad` to a Wii Remote and Nunchuk in its own code.

## Quit

The frontend ends a port with SIGTERM. gptokeyb's exit combination sends SIGKILL 3 s later. **A port must flush its saves and exit
within 1 s of SIGTERM.**

- `install_quit_signals()`, once per process, installs handlers for SIGTERM and SIGINT that set a flag and write to a pipe.
  Its order relative to `SDL_Init` does not matter.
- `poll_events(handler)` replaces the port's `SDL_PollEvent` loop. `SDL_QUIT` requests the quit too.
- The main loop checks `quit_requested()` once per frame and wherever it waits. `wait_for_quit()` blocks, with an optional
  timeout, on any number of threads. `quit_signal()` gives the signal, or 0.
- `on_quit(flush)` registers a save flush. `exit_now(status)` runs the flushes once, in order, then flushes stdio and ends the process
  with `_Exit`.
- `exit_after_quit(grace)` starts a thread that calls `exit_now(0)` after `grace`, for a main loop that is stuck. 500 ms suits flushes
  of a few hundred KiB. A flush can then run while the game thread is in the middle of a frame, so it must lock what it writes and
  must not wait for a thread that can call `exit_now`.

## Build switches

CMake looks for `SDL2/SDL.h` and `libSDL2` in the target's sysroot, or Homebrew's sdl2-compat on a Mac (`STARLET_SDL2_INCLUDE_DIR`,
`STARLET_SDL2_LIBRARY`). `STARLET_HOST` is on by default when both are found.

`tests/host` uses SDL's dummy drivers. The controller tests need SDL 2.0.14 at run time and are skipped on older versions.
