# Building the PC version (Linux)

Tested on CachyOS / Arch with GCC 15+, CMake 4 and Mesa (Intel Arc).
The scripts assume the project is in `~/nsmbw-port`.

## 1. Dependencies

```fish
sudo pacman -S --needed base-devel cmake ninja ccache mold git python rsync wit
# optional, for debugging and measuring: perf valgrind heaptrack gdb
```

There is no need to install SDL2, glad or toml++: CMake downloads them and links them statically.

## 2. Extract your disc

```fish
cd ~/nsmbw-port
wit extract --psel DATA "/ruta/a/SMNE01.wbfs" game/SMNE01   # /ruta/a = path to your image
# game/SMNE01/sys/main.dol and game/SMNE01/files/ must exist
```

The decompressed RELs used by the recompiler go in `bin_usa/`:
`d_profileNP.rel`, `d_basesNP.rel`, `d_enemiesNP.rel` and `d_en_bossNP.rel`.
They come from `game/SMNE01/files/rels/*.rel.LZ`.

## 3. Build the recompiler (NWiiRecomp)

```fish
cd ~/nsmbw-port/NWiiRecomp      # nsmbw branch
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DSDL_PIPEWIRE=OFF
ninja -C build nwiirecomp       # only the recompiler (nWiiStudio is not needed)
```

## 4. Translate the game and build it

```fish
cd ~/nsmbw-port/recomp
JOBS=4 ./build.sh regen    # translates DOL + 4 RELs to C++ (export/), applies fast dispatch and builds
```

The result is `recomp/export/build/NSMBW`.

- `./build.sh regen` does the full translation. It is only needed if you change the recompiler or `nsmbw.toml`.
  It runs `nwiirecomp`, then `perf/apply_fastdispatch.py`, which creates the O(1) jump table, and then (since R8)
  `perf/apply_r8_codegen.py --prune-only --memview`, which prunes the entry `switch` of each function and gives it a
  `MemView`. Both steps are mandatory: the pruned code needs the R8 runtime (`resume_pruned` and
  `MemView` in `cpu_context.h`). The pass marks the files with `// [reglocals]` and is not applied twice.
- `./build.sh sync` copies the runtime changes (`NWiiRecomp/nWiiRuntime`) to `export/` and rebuilds.
- `./build.sh` rebuilds `export/` as it is.
- `JOBS` controls the parallel jobs. With 16 GB of RAM use 4 at most; the generated code is huge C++ files.
- Fixed options of the script: `-O3`, ccache, mold linker, `-DCMAKE_POLICY_VERSION_MINIMUM=3.5` (CMake 4)
  and `-DSDL_PIPEWIRE=OFF`.

`recomp/nsmbw.toml` is the recompiler configuration:
- paths;
- `[hle_hooks]`: SDK functions that are replaced, such as the Wii Remotes;
- `[[rel_aot]]`: RELs compiled ahead of time, with addresses taken from Dolphin with `scripts/dolphin_rels.py`;
- `hle_skip`.

The runtime only reads `[system]`, `[graphics]`, `[input]` and `[hle]`.

## 5. Run

```fish
cd ~/nsmbw-port/recomp
./export/build/NSMBW ~/nsmbw-port/game/SMNE01 nsmbw.toml
```

Arguments: folder of the extracted game and configuration file.
Save files are stored in `nand/`, next to the `.toml`, unless `[system] nand_dir` says otherwise.
The shader cache goes in `shadercache.bin`, next to the NAND.

If you build on the same machine where other heavy processes are working, use `scripts/lim` (memory limit via systemd):
`~/nsmbw-port/scripts/lim ./export/build/NSMBW ...`

## 6. Packaging for others ("double click" package)

The tested package is in `dist/NSMBW-PC-r6/`:
- `NSMBW`: the executable;
- `nsmbw.toml`: only the runtime sections, without paths from your machine;
- `Jugar`: ELF launcher that runs `jugar.sh`;
- `jugar.sh`: the first time it asks for the `.wbfs`, checks that it is SMNE01 and extracts it with `wit`;
- `crear_reporte.sh`;
- `LEEME.txt`.

For a new version:

```fish
cp recomp/export/build/NSMBW dist/NSMBW-PC-r6/NSMBW
tar -I 'zstd -19 -T4' -cf dist/NSMBW-PC-rX.tar.zst -C dist NSMBW-PC-r6
```

The executable only depends on `libc`, `libstdc++` and `libm`; SDL2 is linked statically and OpenGL is loaded at run time.
It works on any modern x86-64: build without `-march=native`.

---

[Leer en español](COMPILAR_PC_LINUX.md)
