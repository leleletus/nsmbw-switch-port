# The app NSMBWnx (`NSMBWnx.nro`)

What people open on the console, Switch 1 and Switch 2. It contains nothing from the game, so it can be downloaded, be in a store and
update itself. The game itself is `NSMBWnx.game`: code translated from the disc, which each person builds on a PC from their own copy.

```
sdmc:/switch/NSMBWnx/
  NSMBWnx.nro     this app
  NSMBWnx.game    the game, built with tools/construir_nro
  data/           the files of the disc
```

**With everything in place it goes straight into the game.** It only stops when something is missing or when there is something new.
Without internet, or if GitHub does not answer in about 4 seconds, the game starts. Tap L while it checks to see the panel.

- Checks that `NSMBWnx.game` is there and complete, `main.dol` by SHA-256, and every other file against the disc's own list
  (`fst.bin`), so an interrupted copy is found before playing. It only reads them. Files changed on purpose: X, and it does not warn again.
- If something is missing, shows the steps and a QR code of this repository, where the PC tool is.
- Updates itself from this repository's releases: asks first, checks size and SHA-256, and keeps the old file until the next start.
- Says when there are improvements to the game, which has to be built again on the PC. Only then: an update of the app alone does not ask
  for it.

An older installation, where the game was called `NSMBWnx.nro`, still works while this app is somewhere else. English, or Spanish when
the console is in Spanish.

## Versions

- [`../VERSION`](../VERSION): this app and the release (`v1.0.7`).
- [`../VERSION_GAME`](../VERSION_GAME): the last version that changed the game part. When `runtime/`, `recompilador/` or the passes
  change, set it to the new `VERSION`; otherwise leave it, and nobody is asked to build again.

## Build

```
make                                        # Switch 1: devkitA64, libnx, switch-curl
DEVKITPRO=<overlay> make OUT=NSMBWnx-Switch2     # Switch 2: see below
make pc && python3 tests/run_tests.py <SMNE01 folder> <NSMBWnx.game you built> [pictures folder]
```

The Switch 2 build uses a devkitPro folder whose `libnx/` is [libounce](https://github.com/ouncebrew/ounce-devkit) and whose compiler
adds `-D__SWITCH2__`.

The tests run the same code on a PC, with a local server in place of GitHub: right and wrong discs, missing and cut files, damaged
lists, and updates that finish, fail, are cancelled or do not match their SHA-256.

`runtime/nWiiRuntime/src/platform/switch/kit/` holds the screens, the QR code and the updater. The game uses the same screens for its
own messages. `stb_truetype.h` is by Sean Barrett (public domain).

## Release files

`NSMBWnx-Switch1.nro` and `NSMBWnx-Switch2.nro`, less than 1 MB each. The names are fixed: each console looks for its own. **Never attach
`NSMBWnx.game` to a release, nor any `.nro` of tens of MB: that is code translated from the game.**
