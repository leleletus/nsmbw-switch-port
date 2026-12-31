# Building the Switch .nro

The `.nro` uses the **same generated code** as the PC version (`recomp/export`) plus the NWiiRecomp runtime.
Everything specific to the Switch is inside `#ifdef __SWITCH__` or in `nWiiRuntime/src/platform/switch/`.
Build the PC version first: see [BUILDING_PC_LINUX.md](BUILDING_PC_LINUX.md).

## 1. devkitPro

Install devkitPro (devkitPro pacman on Arch) and then:

```fish
sudo pacman -S --needed switch-dev switch-sdl2 switch-mesa switch-libdrm_nouveau
```

It is installed in `/opt/devkitpro`: devkitA64 (GCC for ARM64), libnx, SDL2, Mesa (OpenGL/EGL) and libdrm_nouveau.

The port uses **SDL2** (2.28.5), not SDL3, for the window, events and sound. Controllers are read with libnx, not with SDL: see
[MANDOS_SWITCH.md](switch/MANDOS_SWITCH.md) (in Spanish).

## 2. Build

```fish
cd ~/nsmbw-port/switch
./build.sh        # → nsmbw/build/nsmbw.nro (~158 MB, of which ~110 MB are code)
```

`build.sh` does three things:
1. `sync_sources.sh --checked`: takes a copy of `NWiiRecomp/nWiiRuntime` → `runtime-snap/` and of
   `recomp/export` → `export-snap/`. That way, if someone edits the runtime in the middle of a build, it does not break it.
   Before that it checks that the runtime compiles on the PC.
2. The first time it configures with CMake using `cmake/nsmbw-switch.cmake`:
   - devkitPro `Switch.cmake`;
   - `-O2 -ffp-contract=off`: no implicit FMA, so that floating point gives the same results as on PC;
   - `NWII_PLATFORM_SWITCH=1`.
3. `ninja -j4`.

Times: if `cpu_context.h`, `config.h`, `nwii_env.h` and `functions.h` do not change, it rebuilds in ~1 min.
If they change (or after `recomp/build.sh regen`), it takes ~20 min with `-j4`. If other processes are using the memory slice,
build with `-j3` or `-j2` (`ninja -C nsmbw/build -j3` after `./sync_sources.sh --checked`): at -j3 alongside other
builds it was once killed by the 6.5 GB cap of `scripts/lim`.

The SHA-256 of `game/SMNE01/sys/main.dol` is computed at configure time. The `.nro` checks it at startup and
warns if the disc is not the right revision.

## 3. Assemble the SD card folder

```
SD:/switch/NSMBWnx/
├── NSMBWnx.nro      ← the app you open (setup_app/: make)
├── NSMBWnx.game     ← nsmbw/build/nsmbw.nro renamed
├── cache/shadercache.bin  ← (R8, recommended) shipped shader cache: switch/NSMBWnx/cache/
└── data/            ← sys/ and files/ of the extracted disc
```

`config.toml`, `save/`, `cache/` and `logs/` are created by the game. The cache in `cache/` is the one in
`r8/shaders/cache_switch/shadercache.bin` (201 programs, sources only): without it each new shader is compiled
while playing (~20-50 ms with the separable programs of R8; ~2 s with the linked ones of r7b). If the console already
has its own cache, merge them with `python3 -I r8/shaders/tools/nsc2.py merge <salida> <una> <otra>` (output, first, second). To test with logs, add `debug.toml`
(see [DEPURAR.md](DEPURAR.md), Spanish).

The local working folder is `switch/NSMBWnx/`.

Copy over MTP (DBI → "MTP Responder") from Linux with KDE:

```fish
kioclient copy --noninteractive switch/NSMBWnx "mtp:/DBI MTP Responder/1: SD Card/switch/"
# only the game after rebuilding:
kioclient remove "mtp:/DBI MTP Responder/1: SD Card/switch/NSMBWnx/NSMBWnx.game"
kioclient copy --noninteractive switch/NSMBWnx/NSMBWnx.game "mtp:/DBI MTP Responder/1: SD Card/switch/NSMBWnx/"
```

### Where it looks for its files

`choose_root()` in `switch_platform.cpp` searches in this order and uses the first folder that has the game:
1. the folder of the `.nro`, which hbmenu passes in `argv[0]`;
2. `sdmc:/switch/NSMBWnx/`;
3. `sdmc:/nsmbw/` (old installations).

The old names still work: `SMNE01/`, `nsmbw.toml`, `nand/` and `env.txt`.

## 4. Testing on citron (emulator)

```fish
cd ~/nsmbw-port/switch
./citron_test.sh <ruta.nro> 600 citron-test/miprueba
```

(`<ruta.nro>` = path to the `.nro`.) It opens citron inside a headless KWin, with no window and no sound. citron's SD card is
`~/.local/share/citron/sdmc`. Put `switch/NSMBWnx/` there with `data/` and a `debug.toml` with `NWII_XFBDUMP`
to get captures.

The script puts the PC in **"performance"** mode before the test: work is always done at maximum power.
With `PERFIL=ahorro` it runs in power saving mode, only if requested.

citron on the PC is **slower than a real Switch**. On the startup notice screens, the real Switch ran at 60 fps and
citron at 26-49 fps. That is why it is a stricter test: what reaches a stable 60 fps on citron should run at
60 fps on the console. It is tested on the real Switch only when citron already runs at a stable 60.

## 5. Memory

It has to be opened with *title takeover*: hold R while opening a game. That gives ~3.2 GB.
In applet mode there are ~400 MB and the `.nro` needs more than 430 MB.

---

[Leer en español](COMPILAR_SWITCH.md)
