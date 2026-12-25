# Toolchain for the Switch 2 NRO (kaiHEN homebrew, libounce), Vulkan backend. Use it inside the ounce-devkit image.
# libounce's Switch2.cmake sets the CPU flags (-mcpu=cortex-a78c+crypto), __SWITCH2__ and NINTENDO_SWITCH2;
# __SWITCH__ / NINTENDO_SWITCH stay set, so the Switch code paths apply.
if(NOT DEFINED ENV{DEVKITPRO})
  set(ENV{DEVKITPRO} /opt/devkitpro)
endif()
include($ENV{DEVKITPRO}/libounce/cmake/Switch2.cmake)
# NWII_FASTMEM=0: access faults never reach a homebrew's own handler on kaiHEN, so every guest access is range-checked.
set(NWII_NX_OPT "-O2 -DNDEBUG -DNWII_FASTMEM=0 -ffp-contract=off -fomit-frame-pointer -fvisibility=hidden")
set(CMAKE_C_FLAGS_RELEASE "${NWII_NX_OPT}" CACHE STRING "" FORCE)
set(CMAKE_CXX_FLAGS_RELEASE "${NWII_NX_OPT}" CACHE STRING "" FORCE)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "" FORCE)
add_compile_definitions(NWII_PLATFORM_SWITCH=1)
