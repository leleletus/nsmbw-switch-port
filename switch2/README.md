# Switch 2 build

Native Switch 2 homebrew (kaiHEN, libounce) with a **direct Vulkan 1.3 renderer**
(`runtime/nWiiRuntime/src/hle/gx/dk/vkgl.cpp`). The earlier Switch 2 build drew with OpenGL through Zink, which translated every
call to Vulkan and drew parts of some scenes in black; this one contains no OpenGL driver.

**Status: experimental.** It runs on a real console at 60 fps (world 1-1, 1080p output). Current emulators cannot run it: they do
not support homebrew Vulkan on Switch 2.

Fixed after the first console tests:
- The game ran 1.63 times too fast: the system tick is 31.25 MHz on Switch 2, not 19.2 MHz as on Switch 1.
- Black bands on surfaces facing up: the driver clips fractional viewports to whole pixels and lost the top row of the light
  maps. Confirmed fixed on the console.
- Sustained drops to 40-53 fps: the system's CPU boost lowers the GPU to 306 MHz. `cpu_boost = "auto"` (`config.toml`, `[switch]`)
  now boosts only while a thread is short of CPU and the GPU is on time. Confirmed on the console (40 minutes of play, 59.1 fps
  average including loads).
- The loading bar flickered because the swapchain was recreated at every step.

## Build

1. Build the Switch 1 `.nro` first with [`tools/construir_nro`](../tools/construir_nro). It generates the game code from your disc.
2. Build the toolchain image: `git clone https://github.com/ouncebrew/ounce-devkit && podman build -t ounce-devkit ounce-devkit`
3. `switch2/build.sh <work folder of construir_nro> <your SMNE01 folder>`

Copy the result to the SD card as `/switch/NSMBWnx/NSMBWnx.game`, next to `data/sys` and `data/files`, together with the app for
Switch 2 (`NSMBWnx-Switch2.nro` from the releases or from [`setup_app/`](../setup_app/README.md)) as `/switch/NSMBWnx/NSMBWnx.nro`.

## Notes

- `cold_gen.py` marks the functions that never ran in the console profile as cold, so they are built for size: less RAM.
- There is no fastmem: kaiHEN does not deliver memory faults to homebrew.
- Threads: render, game CPU, audio mixer, GX worker, sound CPU and audio output each ask for a core of their own, and
  share cores when the title used to launch the homebrew menu allows fewer.
- The first start on a new SD card compiles the shaders, about 15 s; later starts take no noticeable time. Pipelines listed in
  `cache/vkpipes.bin` are built on several cores (three times faster on PC, not measured on the console).
