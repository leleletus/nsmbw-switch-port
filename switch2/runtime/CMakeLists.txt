# nWiiRuntime for Switch 2: SDL2 (Switch 1 portlibs, only events and audio), toml++, glslang and OunceVK's Vulkan.
set(NWII_RUNTIME_DIR "" CACHE PATH "")
set(NWII_GLSLANG_DIR "" CACHE PATH "glslang source (compiled in: the game's shaders are made at run time)")
include(FetchContent)
FetchContent_Declare(tomlplusplus GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git GIT_TAG v3.4.0)
FetchContent_MakeAvailable(tomlplusplus)

set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
add_subdirectory(${NWII_GLSLANG_DIR} glslang EXCLUDE_FROM_ALL)

# No pkg-config: devkitPro's sdl2.pc adds the Switch 1's -march/-mtune, which override -mcpu=cortex-a78c.
set(_dkp $ENV{DEVKITPRO})
add_library(noegl STATIC ${CMAKE_CURRENT_SOURCE_DIR}/../compat/noegl.c)
target_compile_options(noegl PRIVATE -fvisibility=default)
add_library(SDL2-static INTERFACE)
target_include_directories(SDL2-static INTERFACE ${_dkp}/portlibs/switch/include/SDL2)
target_link_libraries(SDL2-static INTERFACE ${_dkp}/portlibs/switch/lib/libSDL2.a noegl)

add_subdirectory(${NWII_RUNTIME_DIR} nwiiruntime)
target_link_libraries(nwiiruntime PUBLIC glslang SPIRV -L${_dkp}/portlibs/switch2/lib -lvulkan)
target_include_directories(nwiiruntime PRIVATE ${_dkp}/portlibs/switch2/include)
target_include_directories(glad PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../compat)

set(_nx_platform ${NWII_RUNTIME_DIR}/src/platform/switch/switch_platform.cpp)
target_sources(nwiiruntime PRIVATE ${NWII_RUNTIME_DIR}/src/platform/switch/switch_input.cpp ${_nx_platform}
    ${NWII_RUNTIME_DIR}/src/platform/switch/update_check.cpp)
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/../../VERSION _nx_version LIMIT_COUNT 1)
set_source_files_properties(${NWII_RUNTIME_DIR}/src/platform/switch/update_check.cpp TARGET_DIRECTORY nwiiruntime
    PROPERTIES COMPILE_DEFINITIONS "NSMBWNX_VERSION=\"${_nx_version}\"" INCLUDE_DIRECTORIES ${_dkp}/portlibs/switch/include)
target_link_libraries(nwiiruntime PUBLIC ${_dkp}/portlibs/switch/lib/libcurl.a ${_dkp}/portlibs/switch/lib/libz.a)
set(NSMBW_GAME_DOL "" CACHE FILEPATH "the user's main.dol: the NRO only accepts that revision")
if(EXISTS "${NSMBW_GAME_DOL}")
  file(SHA256 "${NSMBW_GAME_DOL}" _nx_dol_sha256)
  set_source_files_properties(${_nx_platform} TARGET_DIRECTORY nwiiruntime
      PROPERTIES COMPILE_DEFINITIONS "NWII_NX_EXPECTED_DOL_SHA256=\"${_nx_dol_sha256}\"")
endif()
