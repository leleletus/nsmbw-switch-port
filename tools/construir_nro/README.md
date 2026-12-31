# construir_nro: NSMBWnx from your copy of the game, with a single command

`construir_nro.py` runs the whole chain of the port on your machine, starting from **your own copy** of New Super Mario
Bros. Wii (USA, `SMNE01`, revision 1):

1. validates the game and, if it is an `.iso`/`.wbfs` image, extracts it;
2. recompiles the game code (PowerPC → C++) with the NWiiRecomp recompiler and the port's changes;
3. applies the port's passes to the generated code (the same ones the published binaries carry);
4. compiles and links the NRO with devkitPro (devkitA64 + libnx) and prepares the SD card folder.

This tool **ships nothing from the game**: no generated code, no objects, no keys. Everything that comes from the game
is generated in your working folder. What it ships is the port's scripts, lists of addresses/functions, hand-written
patches (stored without context, so that they carry not a single line of generated code), the SHA-256 sums
of the code that must come out and the PGO profiles (execution counters, see below).

```
python3 construir_nro.py --juego <carpeta|juego.iso|juego.wbfs> --trabajo <carpeta> [--jobs N] [--sin-pgo] [--docker] [--lang en|es]
```

(`--juego` = game folder or image, `--trabajo` = working folder. The tool's messages are in English;
`--lang es` switches to Spanish, which is also chosen automatically when `LC_ALL` / `LC_MESSAGES` / `LANG` starts with
`es` (`--lang en` forces English). Output from the port's passes and build scripts in the logs is still in Spanish.)

When it finishes it says where `NSMBWnx.game` (with its SHA-256) and the SD card folder are:

```
<trabajo>/salida/NSMBWnx.nro            the app you open on the console (nothing from the game)
<trabajo>/salida/NSMBWnx.game           the translated game: only for you, do not share it
<trabajo>/salida/NSMBWnx.elf            the game, with symbols (for debugging)
<trabajo>/salida/sd/switch/NSMBWnx/     copy this folder to the SD card (app, game and data/ with the game files)
<trabajo>/registros/<etapa>.log         everything each stage did
```

## Requirements

| | Linux (native) | Windows | 
|---|---|---|
| Python | 3.7 or newer | 3.7 or newer (only to launch; the build runs inside Docker) |
| devkitPro | `devkitA64`, `libnx` and the portlibs `switch-sdl2`, `switch-mesa`, `switch-glm`, `switch-curl`, `deko3d` (`sudo dkp-pacman -S switch-dev switch-sdl2 switch-mesa switch-glm switch-curl deko3d`), with `DEVKITPRO` exported | `--docker` (official image `devkitpro/devkita64` + Docker Desktop with WSL2) |
| Other | `git`, `cmake` ≥ 3.20, `ninja`, a C++ compiler for the PC (`g++`), `xz` | Docker Desktop. To read `.iso`/`.wbfs`: `wit` or `DolphinTool` (or extract the disc first with Dolphin) |
| Disk | ~3 GB free in `--trabajo` (measured below) + ~2 GB for the Docker image if you use it | same |
| RAM | 8 GB (with `--jobs 4`); `main_output.cpp` alone asks for ~3.5 GB | same (assign RAM to WSL2) |

The first time it downloads from GitHub, if you do not give it local copies: the NWiiRecomp recompiler (at its commit
`595f176`), Dolphin's signature database `totaldb.dsy` (checked by SHA-256), toml++ v3.4.0 and devkitPro/uam
(commit `5a5afc2`). To avoid using the network: `--recompilador <dir> --uam <dir> --tomlplusplus <dir>`.

### Linux

```
export DEVKITPRO=/opt/devkitpro
python3 tools/construir_nro/construir_nro.py --juego ~/juegos/NSMBW --trabajo ~/nsmbw_construir --jobs 8
```

### Windows (Docker Desktop + WSL2)

1. Install Docker Desktop (with the WSL2 engine) and Python 3 for Windows.
2. From the repository folder:
   ```
   python tools\construir_nro\construir_nro.py --juego D:\juegos\NSMBW.wbfs --trabajo D:\nsmbw_construir --docker --jobs 6
   ```
   Stage 1 (reading and validating the game) runs on Windows with `preparar_sd.py` (for `.iso`/`.wbfs` it needs `wit` or
   `DolphinTool`); the rest runs inside the `construir_nro_nsmbw:1` image, which is built automatically from
   `devkitpro/devkita64` with `docker/Dockerfile` (it adds python3, git, cmake, ninja and g++).
   With WSL2 and without Docker, the Linux route inside the distribution also works.

Why not an AppImage or a single executable? devkitPro's cross compiler (GCC for AArch64 + newlib +
libnx + Mesa/SDL from the portlibs) weighs several GB and has its own installer and package repository; putting it in
an AppImage would mean redistributing all of it, keeping it up to date by hand, and it still would not work on Windows. The
official devkitPro Docker image is already exactly that environment, versioned and maintained by them, and works the same on
Linux and Windows (WSL2).

## Stages

Each stage saves a fingerprint of its inputs in `<trabajo>/estado/<etapa>.json`; if you run the same
command again, finished stages whose inputs did not change are skipped (the build can be resumed after an interruption).
`--hasta <etapa>` stops at that stage; `--rehacer <etapa>` repeats it (and the following ones).

| stage | what it does | measured time (*) |
|---|---|---|
| `juego` | validates with `tools/preparar_sd/preparar_sd.py` (ID, revision, SHA-256 of `main.dol`, files according to `fst.bin`); extracts `.iso`/`.wbfs`; decompresses the 4 RELs (`files/rels/*.rel.LZ`, Nintendo LZ77) | < 1 s (folder) |
| `herramientas` | copies/clones NWiiRecomp, applies `recompilador/cambios_locales_completos.patch` (or sees that it is already applied) and builds `nwiirecomp` and `jtdump` with the PC compiler (only recompiler + analyzer + loader: no SDL or interface) | ~20 s |
| `recompilar` | `main.dol` + 4 RELs → `export/` (87 `output_N.cpp` + `main_output.cpp`), base passes `apply_fastdispatch.py` and `apply_r8_codegen.py --prune-only --memview`, jump table `jt.txt` | ~15 s |
| `pasadas` | the port's passes, in this order: cpucode (`apply_r9_cpucode/axfx/psq/axfx_fast`), fastmem (`apply_r12_fastmem.py`), A2 (reverb, `output_24`), G6 entry/notrace/inline, G6c (`apply_g6c.py --proto 3`), G7 (`--feat stfs,psq,fp,poll,icm,disp,cr`), S2; then A43 (reverb kernel 4) and the native water unit (`gen_w_agua.py`, W). **Each step is compared with `referencia/*.sha256`** | ~2.5 min |
| `uamlib` | builds uamlib (deko3d shader compiler: devkitPro/uam + `material/uam_r15dk.patch`) and leaves it as `libuamlib_ns.a` (everything local except `uamlib::Compile`) | ~30 s with `-j8` |
| `vista` | build tree: `export/` + runtime (`runtime/nWiiRuntime`, the m6s one = m6q + corrected tilt + CPU request to sys-clk, removed on losing focus) + GLAD; every source and header starts with `#line 1 "<ruta original>"` (original path, see PGO) | < 5 s |
| `compilar` | CMake + ninja with devkitA64: `main_output.cpp` alone and then everything with `-jN`; the native water; linking (with PGO: hot/cold pairs + m6q L order); `nacptool` + `elf2nro`; checks the fastmem table (0 malformed) and that `[WAGUA]` is present | ~11.5 min with PGO, ~7.5 without PGO (`-j8`) |
| `sd` | `preparar_sd.py` copies the game data and the NRO to `salida/sd/switch/NSMBWnx/` | ~10 s |

(*) On a laptop with 12 threads and 32 GB (Linux, devkitA64 GCC 16.1.0, `--jobs 8`), 16 November 2026, from an empty
working folder and with the game already extracted: **14.7 min in total** (881 s). RAM: ~7 GB above what the system
was already using (peak of `main_output.cpp` + 7 compilations at once); with `--jobs 4`, 8 GB are enough.
Space in `--trabajo`: **2.9 GB peak, 2.1 GB when finished** (generated code 0.6 GB, view 0.3 GB, objects 0.4 GB,
uamlib 0.25 GB, output 0.6 GB of which 0.34 GB is the copy of the game data for the SD card). Docker: + ~2 GB of image.

## PGO: what it is and why it can be used here

PGO (profile-guided optimization) compiles the game code knowing which branches actually run on the
console. The profiles are `.gcda` files: execution **counters** per function and per branch, not code. They come
in `perfiles/m4_all_codigo_generado.tar.xz` (88 files, 9.2 MB uncompressed, **1.1 MB** compressed) and are the ones
used by the published m6q binary.

But each counter is tied bit for bit to the generated code: GCC associates it with each function by a checksum of its control
flow graph and of its name/file path, so they only work if the sources are exactly the same. That is why:

- **The tool checks each step** against the SHA-256 sums in `referencia/` (taken from the trees used to
  make m4/m5/m6q). Tested on 16 November 2026 from scratch on a new machine (`game/` from the user's copy):
  the recompilation and the 9 passes give **the same 96 files byte for byte** as `r9/r17pgo/m4src/export`, and
  `output_24` (A43) and `w_agua_gen.cpp` (W) the same as m6q.
- GCC puts the file path into each function's checksum; the `vista` stage puts `#line 1 "/home/…/r17pgo/m4src/…"`
  at the beginning of every source and header (the compiled code does not change; it is only the name GCC "sees") and the
  `compilar` stage renames the `.gcda` files to the object paths of your build. Verified: the `output_10` object
  compiled this way from another folder is identical (full disassembly) to the m6q one.
- `.gcda` files carry the GCC version: **PGO is only used with `aarch64-none-elf-gcc` 16.1.0** (the devkitA64 one
  they were taken with). With another version, or if something does not match the reference, the tool builds **without PGO**
  and says so (`PGO: no (motivo)`, motivo = reason). Force it with `--sin-pgo`.
- Without PGO you lose performance in the game thread: PGO was worth **~3.5-4 ms per frame** (v1 Switch at 1020 MHz,
  measurements from r17pgo/r33g7); without it the game stays below 60 fps in heavy scenes (water, castle).
  The L link order and the front K flags (`-fno-jump-tables -freorder-blocks-and-partition`) are also omitted,
  since they only make sense with a profile (`--orden` applies the L order without PGO too; not measured).
- The tool does not use `symbols/` or `NSMBW-Decomp/` (third party): SDK function names come from Dolphin's signature
  database (`totaldb.dsy`), which the recompiler reads on your machine.
- For new profiles (another compiler or other code): `r9/r17pgo/pgo_release.sh prep|finish` of the project
  (instrumented NRO → train for 900 s on the console → collect `.gcda`), and replace the `.tar.xz`.

## What is tested and what is not

Tested on 16 November 2026, from start to finish, on Linux (CachyOS, devkitA64 GCC 16.1.0, cmake 4.4, ninja 1.13, Python
3.14), starting from the extracted disc folder and an empty working folder, with local copies of the
recompiler, uam and toml++ (`--recompilador`, `--uam`, `--tomlplusplus`):

| what | result |
|---|---|
| game validation and decompressed RELs | fine (the RELs give the same code as those in `bin_usa/`) |
| recompilation + 9 passes + A43 + water | **all 96 sources, byte for byte, equal to those of m5/m6q** (`r17pgo/m4src/export`), checked against `referencia/` at each step |
| default NRO (PGO + K + pairs + L order, with the `main.dol` check) | it is produced; fastmem table **871,162 entries, 0 malformed** (= m6q); `[WAGUA]` present; of the 101,893 functions of m6q, **101,884 identical**; only `early_init`, `LogSink::write` (and the `__nx_mod0` header) differ, plus 3 from `std::string`: what the `main.dol` check adds (see below) |
| NRO with `--sin-comprobar-dol` | **`.text`, `.data` and fastmem table identical byte for byte to m6q** (`r9/r45p/bin/m6q.elf`); `.rodata` differs in 15 bytes: the build date and time (`__DATE__`/`__TIME__`) |
| repeating from scratch | the same code (only the build date changes) |
| `--sin-pgo` | it is produced (7.4 min build with `-j8`); fastmem 723,842 entries, 0 malformed; `.text` 57.7 MB (with PGO 62.6 MB). **Performance not measured on the console** |
| resuming | tested by hand over several batches (finished stages are skipped; ninja and the generated code objects are only rebuilt if they change) |

**m6r** (16 November 2026, m6q runtime + two Switch-only changes, patch in `r9/r47final/m6r_vs_m6q.patch`):
motion tilt corrected out of the box (`tilt_invert = false` now gives the direction that `true` gave before) and
CPU request to sys-clk (`src/platform/switch/sysclk_client.cpp`, `[switch] cpu_mhz = 1224`, `0` = nothing;
`NWII_NX_SYSCLK_OFF=1` turns it off). Built with this tool from an empty folder (PGO + L order, 12.8 min):
the 12 steps of the generated code `= referencia` (match the reference); fastmem 871,162 entries, 0 malformed; compared with the default NRO
of m6q, of 101,895 functions **101,887 identical** (only relocation fields change) and only those of the touched runtime
differ (`early_init`, `shutdown`, `apply_env`, `poll_pad` with the tilt, `__nx_mod0`) plus the new
`sysclk_start`/`sysclk_stop`. NRO sha256 `cdf3085581ce7f09d2e50394566e6f629cb1d83687a2f9641a9aa447c8677279`.
Tested on the console (Horizon OC, `hoc:clk` API 2): it requests 1224 MHz; but HOME → close program kills the process without
`shutdown()`/`atexit` and the override stayed set. **m6s** fixes it: with an applet hook it removes the override on
losing focus (HOME, sleep) and requests it again on regaining it (`[NX] sys-clk: quitado (foco perdido)` /
`pedido (foco recuperado)`); patch `r9/r47final/m6s_vs_m6q.patch`. On the console the focus hook did not get to run before closing, so
**m6t** also blocks the exit (`appletLockExit`) while there is a session with sys-clk: HOME → close arrives as
ExitRequested, the game removes the override (`quitado (salida pedida)`), flushes the log and exits through `shutdown()`
(`appletUnlockExit`); a guard thread unblocks the exit after 3 s and terminates the process after 6 s no matter what.
Patch `r9/r47final/m6t_vs_m6q.patch`; m6t not yet tested on the console.

What is **not** tested:
- **No NRO from this tool has been run on the console yet.** The `--sin-comprobar-dol` one has the same
  code as m6q (measured and verified on the console), so it is expected to behave the same; the default one adds
  the `main.dol` check at startup.
- **`--docker` is not tested** (there was no Docker on the test machines and no network to download the image). Neither is
  Windows. The `devkitpro/devkita64:latest` image may ship a GCC other than 16.1.0: in that case the tool builds
  without PGO (it warns).
- **Dependency download** (cloning NWiiRecomp, uam and toml++, downloading `totaldb.dsy`) is not tested: the
  tests used local copies. In particular, that the patch `recompilador/cambios_locales_completos.patch` applies
  cleanly on a freshly cloned commit `595f176`.
- Reading `.iso`/`.wbfs` (it uses that of `preparar_sd.py`, tested separately with its `--autotest`).
- `--orden` without PGO, `--permitir-distinto`.

About the `main.dol` check: the runtime includes a check (the NRO refuses to start, with a message,
if the `main.dol` on the SD card is not the SMNE01 rev 1 one) that is enabled by building with the path to `main.dol`. **m6q does not
have it**: in its build the definition did not reach the file (`switch_platform.cpp` was compiled without
`NWII_NX_EXPECTED_DOL_SHA256`). This tool sets it by default; `--sin-comprobar-dol` removes it and gives the same
code as m6q.

Another quirk of m6q that the tool reproduces on purpose: `output_24` (reverb kernel 4, A43) was compiled with
PGO but **without** the front K flags (`-fno-jump-tables -freorder-blocks-and-partition`), because the A43 recipe
copied the command from `k_cmds.txt`, which does not have them. It is left that way so that the binary is the measured one.

## Common problems

- **"cannot find devkitA64"**: install devkitPro and export `DEVKITPRO=/opt/devkitpro`, or use `--docker`.
- **"main.dol is not the one of SMNE01 revision 1"**: the port only works with the USA revision 1 disc (the
  code was generated from that exact `main.dol`). Revisions 0/2 and the European/Japanese versions do not work.
- **"the recompilation does not reproduce the reference code" / "pass X does not give the reference sources"**: something
  in the chain is not what is expected (another version of the recompiler or of the patch, a damaged REL). Look at
  `registros/recompilar.log` or `registros/pasadas.log`. `--permitir-distinto` continues anyway, without PGO and with no guarantees.
- **It runs out of memory while building**: lower `--jobs` (each compilation of generated code asks for ~0.9 GB; somewhat
  more with PGO). `main_output.cpp` is built alone and asks for ~3.5 GB.
- **No network**: pass `--recompilador`, `--uam` and `--tomlplusplus` with local copies (the signature database
  `totaldb.dsy` is taken from `<recompilador>/third_party/dolphin-sigdb/` if present).
- **Resuming**: run the same command again; `--rehacer compilar` rebuilds only the NRO.
- **Windows without Docker**: not supported (the build needs devkitPro's Linux tools); use
  `--docker` or the Linux route inside WSL2.

## Files

| path | what it is |
|---|---|
| `construir_nro.py` | the tool (Python standard library only) |
| `pasadas/` | the port's scripts over the generated code (copies of `perf/`, `r9/cpucode`, `r9/r12fm`, `r9/r20g6`, `r9/r30g6c3`, `r9/r33g7`, `r9/r35m4`, `r9/r44w`), `aplicar_u0.py` (applies patches without context), `jtdump.cpp`, `g7.h` (the variant d one, with the `ctr==0` fix), `cruces.py`/`orden_pares.py` (link order), `check_fm_tab_g5.py` |
| `material/` | lists of addresses/functions (`prof_mmio_list.tsv`, `inline_*.txt`, `g5_exclude_g6b.txt`), hand-written patches without context (`a2_`/`a43_output_24.U0.patch`), the water hook (`w_agua_hook.inc`, `w_agua_cola.h`), the m6q L order, the recompiler configuration and the uam patch |
| `referencia/` | SHA-256 of what must come out at each step (`00_recomp` … `09_s2`) |
| `perfiles/` | PGO profiles of the generated code (m4_all) |
| `compilacion/` | CMake project of the NRO (copy of the one in `switch/` and `r9/r17pgo/cmake`), uamlib |
| `terceros/` | third-party generated files that do not need regenerating: GLAD (GL 3.3 core loader, glad v0.1.36) and `uam_gen` (Mesa's bison/flex/mako output for uam) |
| `docker/Dockerfile` | image for `--docker` |

Licenses: the NWiiRecomp recompiler has its own non-commercial use license (see `recompilador/UPSTREAM.md` and
`LICENSE_NWiiRecomp` in the repository); uam/Mesa and GLAD have their own (MIT and similar).

---

[Leer en español](LEEME.md)
