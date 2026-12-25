# Native NSMBW: documentation

Native port of **New Super Mario Bros. Wii** (USA, `SMNE01`) for Linux PC and Nintendo Switch (homebrew),
made by **static recompilation** with NWiiRecomp.

The game's PowerPC code is translated once to C++ and compiled like a normal program (x86-64 or ARM64).
The parts of the Wii system are reimplemented in the runtime: GX graphics → OpenGL, audio, Wii Remotes and NAND.
It is not an emulator.

> **This repository does not include the game.** To generate the code and to play you need your own
> extracted NSMBW USA disc (SMNE01, revision 1). Do not upload `game/`, `bin_usa/`, `recomp/export/`
> (it is code derived from the game), `nand/`, or compiled binaries to GitHub.

## Documents

| Document | For whom | Contents |
|---|---|---|
| [PLAYING_ON_PC.md](PLAYING_ON_PC.md) | Linux players | ready package, controls, multiplayer, reporting bugs (F11/F12) |
| [PLAYING_ON_SWITCH.md](PLAYING_ON_SWITCH.md) | Switch players | SD card folder, how to open it, controllers and Joy-Con, `config.toml` |
| [BUILDING_PC_LINUX.md](BUILDING_PC_LINUX.md) | developers | dependencies, extracting the disc, recompiling, building the PC executable, packaging |
| [BUILDING_SWITCH.md](BUILDING_SWITCH.md) | developers | devkitPro/libnx, building the `.nro`, assembling the SD card folder, citron |
| [DEPURAR.md](DEPURAR.md) (Spanish) | developers | `debug.toml`, `NWII_*` variables, captures, headless tests, Dolphin as a reference |
| [KIT_PORTS_WII.md](KIT_PORTS_WII.md) (Spanish) | developers | design of a kit to port other Wii games |
| [GUIA_PORTS_RECOMPILACION.md](GUIA_PORTS_RECOMPILACION.md) (Spanish) | developers | lessons and advice for future ports (Wii, 3DS, in general): translator, runtime, graphics, 1:1 tests |
| [switch/README.md](switch/README.md) (Spanish) | developers | Switch technical reference (CPU, system, GPU, real benchmark, hot functions) and R10 performance plan |

## Project structure

```
NWiiRecomp/        recompiler + runtime (nsmbw branch with the changes of this port)
recomp/            nsmbw.toml (recompiler config), build.sh, export/ (generated C++, NOT uploaded)
switch/            .nro project (cmake/, nsmbw/, runtime/, build.sh, sync_sources.sh)
perf/              apply_fastdispatch.py (mandatory post-step) + performance experiments
scripts/           utilities (lim, estado.sh, dolphin_rels.py, dolcg.py ...)
oracle/            1:1 comparison with Dolphin
docs/              this documentation
```

---

[Leer en español](README.es.md)
