# NSMBWnx Setup

A small homebrew program (Switch 1 and Switch 2) for people who install the port. It contains nothing from the game, so unlike
`NSMBWnx.nro` it can be downloaded.

**With everything in place it goes straight into the game.** It only stops when something is missing or when, with internet, there is a
newer version. Without internet, or if GitHub does not answer in about 4 seconds, the game starts. Press L while it checks to see the panel.

- Checks that `sdmc:/switch/NSMBWnx/NSMBWnx.nro` is there and complete, and shows its version.
- Checks the game files: `main.dol` by SHA-256 and every other file against the disc's own list (`fst.bin`), so an interrupted
  copy is found before playing. It only reads them.
- If something is missing, shows the steps and a QR code of this repository, where the PC tool is.
- Says when a new version of the port is out. The port itself has to be built again on the PC.
- Updates itself from this repository's releases: asks first, checks size and SHA-256, and keeps the old file until the next start.

It works offline too; only the update check needs internet. English, or Spanish when the console is in Spanish.

## Build

```
make                     # Switch 1: devkitA64, libnx, switch-curl
DEVKITPRO=<overlay> make OUT=NSMBWnx-Setup-Switch2     # Switch 2: see below
make pc && python3 tests/run_tests.py <SMNE01 folder> <NSMBWnx.nro you built> [pictures folder]
```

The version is the one in [`../VERSION`](../VERSION), shared with the port. The Switch 2 build uses a devkitPro folder whose
`libnx/` is [libounce](https://github.com/ouncebrew/ounce-devkit) and whose compiler adds `-D__SWITCH2__`.

The tests run the same code on a PC, with a local server in place of GitHub: right and wrong discs, missing and cut files, damaged
lists, and updates that finish, fail, are cancelled or do not match their SHA-256.

`runtime/nWiiRuntime/src/platform/switch/kit/` holds the screens, the QR code and the updater. The port uses the same screens for
its own messages. `stb_truetype.h` is by Sean Barrett (public domain).

## Release files

`NSMBWnx-Setup.nro` and `NSMBWnx-Setup-Switch2.nro`. The names are fixed: each console looks for its own. **Never attach
`NSMBWnx.nro` to a release: it holds code translated from the game.**
