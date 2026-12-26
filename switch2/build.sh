#!/usr/bin/env bash
# Builds the Switch 2 NRO (Vulkan renderer, kaiHEN homebrew) inside the ounce-devkit image.
#   switch2/build.sh <construir_nro work folder> <SMNE01 folder>      JOBS=4 by default
# The first folder is the --trabajo folder of tools/construir_nro, after a complete Switch 1 build: it holds the game code
# generated from your own disc (gen/export, gen/wagua). Result: <work folder>/salida/NSMBWnx_switch2.nro
set -euo pipefail
[[ $# -eq 2 ]] || { sed -n '2,5s/^# \{0,1\}//p' "$0"; exit 2; }
R=$(cd "$(dirname "$0")/.." && pwd); T=$(realpath "$1"); G=$(realpath "$2"); B=$T/compilacion_s2
[[ -f $T/gen/export/functions.h ]] || { echo "no generated code in $T/gen: run tools/construir_nro first"; exit 1; }
[[ -f $G/sys/main.dol ]] || { echo "no sys/main.dol in $G"; exit 1; }
[[ -d $T/deps/glslang ]] || git clone --depth 1 --branch 16.7.0 https://github.com/KhronosGroup/glslang.git "$T/deps/glslang"
[[ -f $T/gen_s2/export/cold_decls.h ]] ||
  python3 "$R/switch2/cold_gen.py" "$T/gen" "$R/tools/construir_nro/material/orden_L_m6q.txt" "$T/gen_s2"
mkdir -p "$T/salida"
# Inside the builder image the toolchain is already here; otherwise the commands run in the ounce-devkit image.
if [[ -d /opt/devkitpro/libounce && -d /src/switch2 ]]; then RUN=(bash -c); else
  RUN=(podman run --rm -v "$R:$R" -v "$T:$T" -v "$G:$G:ro" -w "$T" ounce-devkit bash -c); fi
"${RUN[@]}" "
  set -e
  [[ -f $B/build.ninja ]] || cmake -S $R/switch2 -B $B -G Ninja -DCMAKE_TOOLCHAIN_FILE=$R/switch2/nsmbw-switch2.cmake \
    -DCMAKE_BUILD_TYPE=Release -DNWII_RUNTIME_DIR=$R/runtime/nWiiRuntime -DNSMBW_EXPORT_DIR=$T/gen_s2/export \
    -DNSMBW_WAGUA_DIR=$T/gen_s2/wagua -DNWII_GLSLANG_DIR=$T/deps/glslang -DNSMBW_GAME_DOL=$G/sys/main.dol
  ninja -C $B -j${JOBS:-4}"
cp "$B/nsmbw.nro" "$T/salida/NSMBWnx_switch2.nro"; ls -l "$T/salida/NSMBWnx_switch2.nro"
