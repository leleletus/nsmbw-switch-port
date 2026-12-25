# NSMBW → Nintendo Switch: static recompilation port

Port of **New Super Mario Bros. Wii** (USA, `SMNE01`) to Nintendo Switch (homebrew, NRO format), made by
**static recompilation**: the game's PowerPC code is translated to native C++ (aarch64) with a recompiler and
linked against our own runtime, which reimplements the Wii hardware and system (GX, AX, IOS, controllers, virtual disc…).
It is not an emulator: the game code runs directly on the Switch CPU.

The recompiler is a third-party project (NWiiRecomp, see [`recompilador/UPSTREAM.md`](recompilador/UPSTREAM.md));
everything else (Switch runtime, fixes, optimizations, measurement bench, documentation) is our own work.

> **This repository contains nothing from the game**: no disc, no executable, no assets, no C++ code produced by
> recompiling it, no save files. You need your own legal copy of the game (see [Legal requirements](#legal-requirements)).

The development diaries (`r9/`, `status/`, `docs/HISTORIA.md`, `docs/KIT_PORTS_WII.md`, `docs/switch/`) are in Spanish.

## Current status (16 November 2026): binary `m6q`

Goal: 60 fps on a v1 Switch without overclock, in handheld mode, at the real clocks of that mode (**CPU 1020 MHz / GPU 460 MHz**).
Frames **drawn per second** on the console, same route through five forced scenes (desert · water · sky ·
clouds · castle), image checked and no hangs:

| Scene | Before (g7d + PGO, 15 Nov) | Now (m6q) |
|---|---:|---:|
| Desert | 55 | **59.5** |
| Water (agua_pinguino) | 35 | **57.6** |
| Sky | 41 | **59.5** |
| Clouds | 59 | **60.0** |
| Castle | 47 | **58.2** |
| World selector ("−" on the map) | 39.8 | **59.8** |

Run Q02 in `status/ESTADO.md`. The selector was measured separately (batch P47 → P43). Render time per frame
went down from ~14 ms to 6–11 ms depending on the scene.

Known open items:
- **Water** still does not reach a stable 60 (isolated windows below it and frames >30 ms; the game thread is still at
  ~13.5 ms there). The only lever left is to **regenerate the game code and repeat the PGO** (~7–8 h of machine time).
- **Occasional black background** in the world selector (also seen on PC; investigated in front P, no confirmed cause).
- `m6q` still has to be installed as the default binary and the provisional lines removed from `debug.toml` (see `status/ESTADO.md`).
- `tools/preparar_sd/` (script that prepares the SD card) is added separately: see [`tools/PREPARAR_SD_PENDIENTE.md`](tools/PREPARAR_SD_PENDIENTE.md).

Full timeline: [`docs/HISTORIA.md`](docs/HISTORIA.md). Complete log and measurements: [`status/ESTADO.md`](status/ESTADO.md).

## Repository layout

| Path | Contents |
|---|---|
| `runtime/nWiiRuntime/` | Sources of the final runtime (the `m6q` tree: `src/`, `include/`, `assets/`, `CMakeLists.txt`). |
| `recompilador/` | Local changes on top of the third-party recompiler/analyzer + `UPSTREAM.md` + original license. |
| `r9/<frente>/` | One directory per work front: its `LEEME.md`, patches (`*.patch`, `parches/`) and scripts (`tools/`). |
| `r9/tools_comunes/` | Shared tools (run summary line, verification on the test machine, cleanup plan). |
| `scripts/` | Scripts of the development PC (memory limits, watchdog, build/PGO chains, remote control). |
| `tools/switchctl/` | Control of the Switch over the network (Wi-Fi): measurement bench, run queue, image verification, `debug.toml.maestro`. |
| `docs/` | Guides: building for PC and Switch, playing, debugging, design (deko3d, fastmem), Switch CPU/GPU, `HISTORIA.md`. |
| `status/ESTADO.md` | Status log, newest first (≈ 370 lines). |

The patches in `r9/` are **filtered**: fragments that touched generated game code
(`output_*.cpp`, `*_gen.*`) were removed; only changes to the runtime and the tools remain. The whole patches of some
old fronts (those that only changed generated code) are not included.

Most recent fronts (the ones that produce `m6q`), each with its LEEME (in Spanish):

| Front | Folder | Topic |
|---|---|---|
| V | `r9/r37v` | game → worker → render → retrace synchronization |
| C | `r9/r38c` | core allocation and hangs of the sound CPU (S2) |
| R2 | `r9/r39r2` | render thread |
| D | `r9/r40d` | cheap frame dropping in the worker |
| M | `r9/r41m` | integration m6a…m6i |
| K | `r9/r42k` | cold code out of the hot path + interrupt polling |
| A | `r9/r43a` | making the sound CPU cheaper |
| W | `r9/r44w` | the water frame |
| P | `r9/r45p` | world map and world selector (origin of `m6q`) |

## Improvements and their switches

Everything is controlled with `NWII_*` variables, which on the Switch go in `debug.toml` (key = value in quotes).
Each improvement has a general off switch (`NWII_<FRENTE>_OFF=1` (`<FRENTE>` = front name)) in addition to its own ones. Note: on the Switch,
variables with the value `"0"` are erased except for a list of exceptions, so to turn something off use the `_OFF` or remove the line.
The complete list for each front is in its `LEEME.md`; the essentials:

| Improvement | What it does | Main switches | Turn off |
|---|---|---|---|
| **V** synchronization | the guest idle loop does not sleep after every retrace; elastic VI retrace (the game stops running "chained" at 35 fps) | `NWII_V_WAKE=1`, `NWII_V_LATE=8` | `NWII_V_OFF=1` |
| **C** sound without hangs | fixes a priority lockup and the unprotected AX call list | enabled by default | `NWII_C_SPIN_OFF=1`, `NWII_C_VIGIA_OFF=1`, `NWII_C_AXLIST_OFF=1` |
| **S2** sound off the game thread | the sound CPU runs on its own thread (core 2) | by default | `NWII_S2_OFF=1` |
| **R2** render | cheaper EFB copies, clears, state and texture hashing (render −4 ms) | `NWII_R2_*` (LATEFREE, CLEARTEX, COPYFBO…) | `NWII_R2_OFF=1` |
| **D** cheap dropping | the worker drops frames without parsing everything; merging of the ~1,100 draws of the water surface | `NWII_D_DROPFAST`, `PARSESTOP`, `LIGHTPARSE`, `FASTDECODE`, `FASTPREP`, `NWII_D_MERGE` | `NWII_D_OFF=1` |
| **K** cold code | hot/cold reordering of the generated code (compile time, not runtime) and less frequent interrupt polling | `NWII_POLL_EVERY=128` | `NWII_K_OFF=1` |
| **A** native audio | inlined AX mixer, batched ADPCM, short waits that sleep | `NWII_A_MIX=2`, `NWII_A_NOSPIN=1`, `NWII_A_REQSPIN=200` | `NWII_A_OFF=1` |
| **W** water | native routine for the water/lava surface (byte-identical output) and lightweight writes to the GX pipe | `NWII_W_AGUA=1`, `NWII_W_WGP=1` (`NWII_W_SIM`: tested, does **not** gain, off) | `NWII_W_OFF=1` |
| **M** log | log flushing to the SD card on a separate thread | `NWII_M_LOGBG=1` | `NWII_M_LOGBG_OFF=1` |
| **P** map/selector | draw merging in the display list cache and discarding of off-screen draws; **enabled by default in m6q** | `NWII_P_DLMERGE`, `NWII_P_CULLSKIP` (`TRIPLE`, `KEEPCOPY`, `COPYMRT`: tested, off) | `NWII_P_OFF=1` |

In addition: PGO (profile-guided optimization with a real profile from the console) on the generated code, whose profiles are not
published. Check switches (`*_CHECK`) compare the new path with the old one pixel by pixel on PC.

## How it is built (overview)

There is a single command: `tools/construir_nro/construir_nro.py` (see [`tools/construir_nro/README.md`](tools/construir_nro/README.md)), which starts from your copy of the game and produces the NRO and the SD card data.

1. **Recompile the game** with NWiiRecomp (commit and changes in [`recompilador/`](recompilador/UPSTREAM.md)) from the
   executable and modules extracted from your disc. Output: `output_*.cpp`, `main_output.cpp` (not included).
2. **Build for PC (Linux)**: [`docs/BUILDING_PC_LINUX.md`](docs/BUILDING_PC_LINUX.md); runtime in
   `runtime/nWiiRuntime` (CMake), check bench in `r9/r41m/tools` and `r9/r45p/tools`.
3. **Build the NRO** (devkitA64/libnx): [`docs/BUILDING_SWITCH.md`](docs/BUILDING_SWITCH.md). For m6q:
   `r9/r45p/tools/build_nro.sh` and `nro_completo.sh`; the PGO/function order flow is in `r9/r17pgo`, `r9/r41m/tools/build_pgo_m6.sh`
   and `r9/r42k/tools`. The absolute paths in the scripts point to the original environment: adjust them.
4. The LEEME files in `r9/r41m`, `r9/r45p` and `r9/r44w` explain step by step how `m6i`/`m6q` were produced.

## Installing on the console

Guide: [`docs/INSTALL.md`](docs/INSTALL.md) and [`docs/PLAYING_ON_SWITCH.md`](docs/PLAYING_ON_SWITCH.md).
In short: a Switch with Atmosphère and homebrew; copy to the microSD card the `.nro` and the `nsmbw/` folder with the data
extracted **from your own disc** (`tools/preparar_sd`, not yet added, automates this). To measure or debug, use
`debug.toml` (`tools/switchctl/debug.toml.maestro`) and the network remote control in `tools/switchctl/`
(sys-botbase, nxlink, ftpd). The console IP appears as `<IP_SWITCH>`.

## Legal requirements

- You need **your own legal copy** of the game (NSMBW, USA region). This repository does not include, and must not include,
  the executable, assets, generated game code or save files (`.gitignore` prevents it).
- The third-party recompiler has its own **non-commercial use** license and forbids AI training
  ([`recompilador/LICENSE_NWiiRecomp`](recompilador/LICENSE_NWiiRecomp)); derivative works must keep those conditions.
- "Nintendo", "Wii", "Switch" and "New Super Mario Bros." are trademarks of Nintendo; this project is not affiliated with it.
- License of this repository: the same as the original project it derives from (see `LICENSE`): non-commercial use and attribution. It includes nothing from the game; the NRO is not distributed: each person builds it with `tools/construir_nro` from their own copy.

## What the end user sees (no debugging)

A normal installation (the `.nro` built with `tools/construir_nro` + the data from `tools/preparar_sd`) **shows no
fps counter and writes no logs**: the game starts in silent mode and only saves serious errors to
`logs/nwii_err.log`. There is nothing to disable.

The diagnostic aids are optional and are only enabled if the user asks for them:

- On-screen fps counter: `fps_overlay = true` in the `[switch]` section of `config.toml`.
- Detailed log and profiler: a `debug.toml` file next to the `.nro` (see `tools/switchctl/debug.toml.maestro`,
  which is the one used for measuring). It costs performance; **delete it to play**.

## Performance and console clock (optional)

Measured at stock handheld clocks (CPU 1020 MHz, GPU 460 MHz): 58–60 fps in almost the whole game and ~57.5 in
water levels, where the limit is the CPU. Docked mode does not raise the CPU, so it does not change that case.

Since **m6r**, if the console has **sys-clk** installed (a separate module, it does not come with Atmosphère; its
Horizon OC variant too), **the game itself asks it for a 1224 MHz CPU** while it is open (a temporary "override"; the GPU is not
touched) and removes it on exit. Since **m6s**, when you press HOME (or the console goes to sleep) the game returns the clock to the
sys-clk profile and asks for it again when you go back to the game, so closing the program from HOME leaves it removed.
You do not need to create any profile. Without sys-clk it does nothing and shows nothing. Details:

- It is changed in `config.toml`, `[switch]` section: `cpu_mhz = 1224` (values: 1020, 1122, 1224, 1326, 1428, 1581,
  1683, 1785); **`cpu_mhz = 0` disables it** (sys-clk keeps using its own profiles).
- To measure at stock clocks: `cpu_mhz = 0`, or `NWII_NX_SYSCLK_OFF = "1"` in `debug.toml`.
- The sys-clk override takes precedence over its profiles: if you have a profile with a higher CPU clock for this game, put that value here
  or `0`. If the game closes because of a crash without going through HOME, the override stays until you remove it in the
  sys-clk menu or reboot.
- The 1224 MHz figure is a proportional estimate to get some headroom in water, not yet measured.

Tilting with the controller: since m6r it comes corrected out of the box (`tilt_invert = false`). If your `config.toml` had
`tilt_invert = true` from an earlier version, **change it to `false`** (with `true` the old direction comes back, reversed).

## Final status (16 November 2026): version m6t

Measured on a v1 Switch in handheld mode, GPU 460 MHz, fixed list of five scenes (desert 4 players · water · sky ·
clouds · castle), drawn fps:

| | desert | water | sky | clouds | castle |
|---|---|---|---|---|---|
| Starting point (15 Nov) | 55 | 35 | 41 | 59 | 47 |
| CPU 1020 MHz (stock) | 59.5 | 57.7 | 59.5 | 60.0 | 59.0 |
| CPU 1224 MHz (requested from sys-clk by the game) | 59.8 | 58.9 | 58.4 | 60.0 | 59.1 |

World selector on the map ("−"): from 39.8 to 59.8 fps. Known open item: water levels do not reach a constant 60
at 1020 MHz (the limit is the game thread); see `status/ESTADO.md` for what was tried and discarded.

---

[Leer en español](README.es.md)
