# Contributing

Bug reports, fixes, hardware and SDK accuracy, and performance work are welcome.

## Understand what you submit

Be ready to explain every line you add or remove in your own words. You can use AI assistants: review what they write as you would
review anyone else's code, and say in the pull request that you used one. If you can't explain a change yet, open an issue or a draft
pull request and ask.

## What belongs in Starlet

Starlet models the console and its SDK: GX, the OS, disc, memory card, audio, input and the host services that ports share. Behavior
that one game needs belongs in that game's port. If you aren't sure, ask in an issue.

## Pull requests

- Keep each pull request to one change that a reviewer can read line by line.
- Fix a reported problem or a clear gap. For a larger feature, open an issue first to agree on the approach.
- Follow the surrounding code.
- Add or update a test for each behavior you change. Renderer tests use the recording GL fake in `tests/gx/gles`.
- Say what the change does and how you tested it. For performance changes, give the numbers before and after, and the device.

## Testing

- Install [pre-commit](https://pre-commit.com) and run `pre-commit install` once. `pre-commit run --all-files` checks
  the whole repository.
- Run the tests: `cmake --build build && ctest --test-dir build`.
- Test renderer and performance changes in a port on a handheld as well. Name the ports and the GPU driver (for example Mali r20p0 or
  Panfrost).

## Comments

Write a comment only for something the code cannot show: a hardware or format fact, a constraint from outside, an invariant, or a
measured trade-off. Keep it to one short line. Prefer a clearer name to a comment.

- Public declarations can state thread ownership, lifetime and failure in one or two lines.
- Hardware references and designs that span files go in `docs/`, decisions that are costly to reverse in `docs/adr/`.
- History belongs in git.

Bad, because it repeats the name:

```cpp
// Resident copies whose memory bytes the caller supplied (copy_texture_known).
std::uint64_t known_copies = 0;
```

Good, because the code cannot show it:

```cpp
// A channel with no vertex color reads white, following Dolphin; hardware unverified.
```

## Game data

Keep game files out of the repository: disc images, executables, extracted assets, saves, and code copied from a game or the console
SDK.

## Documentation

Docs live in `docs/`. Each push to master copies them to the GitHub wiki, so don't edit the wiki.

## License

Contributions are licensed under the GNU General Public License v3.0, like the rest of the project.
