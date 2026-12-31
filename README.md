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

## Current status (25 December 2026): version 1.0.6

Goal: 60 fps on a v1 Switch without overclock, in handheld mode, at the real clocks of that mode (**CPU 1020 MHz / GPU 460 MHz**).
Frames **drawn per second** on the console, same route through five forced scenes, image checked and no hangs:

| | Desert (4 players) | Water | Sky | Clouds | Castle |
|---|---:|---:|---:|---:|---:|
| Starting point (15 Nov) | 55 | 35 | 41 | 59 | 47 |
| m6t (16 Nov, OpenGL), CPU 1020 MHz (stock) | 59.5 | 57.7 | 59.5 | 60.0 | 59.0 |
| m6t, CPU 1224 MHz (requested from sys-clk by the game) | 59.8 | 58.9 | 58.4 | 60.0 | 59.1 |
| **1.0.6, deko3d, CPU 1020 MHz (stock)**, with music, one run | **60.0** | **59.4** | **59.7** | **60.0** | **59.6** |

World selector ("−" on the map): from 39.8 to 59.8 fps.

Graphics: the native **deko3d** renderer (`runtime/nWiiRuntime/src/hle/gx/dk/`) is now the default on Switch 1, with less
render-thread load than OpenGL (last row of the table; the `m6t` rows are the OpenGL build). With the CPU at 1785 MHz it averages
59.6 to 60 fps in the five test scenes. OpenGL (Mesa/nouveau) stays available with `backend = "opengl"`
in the `[graphics]` section of `config.toml`. **Updating from an older version:** the old `config.toml` contains that line;
delete it to use deko3d.

**Switch 2:** a separate native build with a direct Vulkan renderer, experimental. See [`switch2/`](switch2/README.md).

Fixed in 1.0.6: a late frame about twice a second in **every level with music**. The game asks for the next piece of the
song every 0.45 s and the SD card was read on the game thread (3 to 11 ms).

Also in 1.0.6, with the effect on the water scene at stock clocks:
- **Disc reads on their own thread**, as the real console does them. No more late frames from the music, and the longest stall at
  the zone change drops from about 200 ms to 37 ms.
- **Native maths** (`src/core/native_math.cpp`): sine, cosine and four matrix functions replace the generated ones at link time.
  Registers and memory were compared after each call against the originals, with no difference (over 5 million calls on PC and 2
  million on the console). Game thread: from 12.7 to 11.7 ms per frame.
- **Fewer discarded frames**: a finished frame may wait its turn when the GX worker falls behind, instead of being thrown away
  (`NWII_QUEUE_FRAMES`, at most one frame of extra latency), and the sound CPU moved to core 0. Discarded: from 37 to 8.

Known open items:
- **Water** drops about 10 frames in its last seconds, when the game thread needs 17 to 19 ms per frame. The rest of the scene
  holds 60.
- **Sky** is limited by the GPU at 460 MHz for a few seconds at the start and at the end of the scene.
- **Occasional black background** in the world selector (also seen on PC; investigated in front P, no confirmed cause).

Full timeline: [`docs/HISTORIA.md`](docs/HISTORIA.md). Complete log and measurements: [`status/ESTADO.md`](status/ESTADO.md).

## Repository layout

| Path | Contents |
|---|---|
| `runtime/nWiiRuntime/` | Sources of the final runtime (the `m6t` tree: `src/`, `include/`, `assets/`, `CMakeLists.txt`). |
| `recompilador/` | Local changes on top of the third-party recompiler/analyzer + `UPSTREAM.md` + original license. |
| `r9/<frente>/` | One directory per work front: its `LEEME.md`, patches (`*.patch`, `parches/`) and scripts (`tools/`). |
| `r9/tools_comunes/` | Shared tools (run summary line, verification on the test machine, cleanup plan). |
| `scripts/` | Scripts of the development PC (memory limits, watchdog, build/PGO chains, remote control). |
| `setup_app/` | [`NSMBWnx.nro`](setup_app/README.md): the app you open on the console, with nothing from the game. It checks the files, updates itself and starts the game (`NSMBWnx.game`, which each person builds on their PC). |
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
extracted **from your own disc** ([`tools/preparar_sd`](tools/preparar_sd/README.md) automates this). To measure or debug, use
`debug.toml` (`tools/switchctl/debug.toml.maestro`) and the network remote control in `tools/switchctl/`
(sys-botbase, nxlink, ftpd). The console IP appears as `<IP_SWITCH>`.

## Legal requirements

- You need **your own legal copy** of the game (NSMBW, USA region). This repository does not include, and must not include,
  the executable, assets, generated game code or save files (`.gitignore` prevents it).
- The third-party recompiler has its own **non-commercial use** license and forbids AI training
  ([`recompilador/LICENSE_NWiiRecomp`](recompilador/LICENSE_NWiiRecomp)); derivative works must keep those conditions.
- "Nintendo", "Wii", "Switch" and "New Super Mario Bros." are trademarks of Nintendo; this project is not affiliated with it.
- License of this repository: the same as the original project it derives from (see `LICENSE`): non-commercial use and attribution. It includes nothing from the game; the game part (`NSMBWnx.game`) is not distributed: each person builds it with `tools/construir_nro` from their own copy.

## What the end user sees (no debugging)

A normal installation (the folder made by `tools/construir_nro`) **shows no
fps counter and writes no logs**: the game starts in silent mode and only saves serious errors to
`logs/nwii_err.log`. There is nothing to disable.

The diagnostic aids are optional and are only enabled if the user asks for them:

- When opened, the `NSMBWnx` app checks that every file of the disc is there and, with internet, whether there is a newer version (at
  most about 4 seconds). With nothing to say it goes straight into the game. The app updates itself; if there are also improvements to
  the game, it says that it has to be built again on the PC. X turns either notice off.
- Performance panel: hidden while playing. **Hold − and + together for 1.5 seconds** to show or hide it (not with a single
  Joy-Con, which only has one of them). With `fps_overlay = true` in `[switch]` it is there from the start. It shows fps, average and worst frame time,
  resolution, CPU and GPU clocks, the load of every core available to the game, and RAM. No measurable cost on Switch 1.
  **While the panel is shown, the title screen always plays the same scenes in the same order**, so that two tests can be compared:
  2-1 (desert), 1-4 (underwater), 7-6 (sky), 3-5 (clouds) and the castle film. Leave the title screen alone: each scene starts after
  about 15 seconds. The list starts again from 2-1 every time the panel is shown; with the panel hidden, the game picks them at random.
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
- What 1224 MHz gives is in the table at the top: about one more frame per second in water.

Tilting with the controller: since m6r it comes corrected out of the box (`tilt_invert = false`). If your `config.toml` had
`tilt_invert = true` from an earlier version, **change it to `false`** (with `true` the old direction comes back, reversed).

---

[Leer en español](README.es.md)
