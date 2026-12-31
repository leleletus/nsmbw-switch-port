# construir_nro: el NRO de Switch = código generado (export/) + runtime (nWiiRuntime/).
# Copia de switch/nsmbw/CMakeLists.txt del proyecto (la que compiló m5_pgo/m6q), con las rutas como variables.
# Las opciones de PGO/flags van en ../cmake/pgo.cmake (CMAKE_PROJECT_nsmbw_switch_INCLUDE).
cmake_minimum_required(VERSION 3.20)
project(nsmbw_switch C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(NSMBW_EXPORT_DIR "" CACHE PATH "carpeta export/ (código generado)")
set(NWII_RUNTIME_DIR "" CACHE PATH "carpeta nWiiRuntime/")
# La versión sale siempre de VERSION_GAME (la última en la que cambió la parte del juego): la app avisa si hay una más nueva.
set(NSMBWNX_NAME "NSMBWnx" CACHE STRING "")
set(NSMBWNX_AUTHOR "leleletus" CACHE STRING "")

# nwiiruntime + glad + SDL2-static/tomlplusplus para libnx.
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../runtime runtime)

file(GLOB NSMBW_GENERATED CONFIGURE_DEPENDS
     ${NSMBW_EXPORT_DIR}/output_*.cpp
     ${NSMBW_EXPORT_DIR}/main_output.cpp
     ${NSMBW_EXPORT_DIR}/fastdispatch.cpp)

add_executable(nsmbw ${NWII_RUNTIME_DIR}/src/core/main.cpp ${NSMBW_GENERATED})
target_include_directories(nsmbw PRIVATE
    ${NSMBW_EXPORT_DIR}
    ${NWII_RUNTIME_DIR}/src
    ${NWII_RUNTIME_DIR}/include)
target_link_libraries(nsmbw PRIVATE nwiiruntime)
# El código generado usa _setjmp/_longjmp de glibc; en newlib son equivalentes.
target_compile_definitions(nsmbw PRIVATE _setjmp=setjmp _longjmp=longjmp)

file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/../../../../VERSION_GAME NSMBWNX_VERSION LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/../../../../VERSION_GAME)
nx_generate_nacp(nsmbw.nacp NAME "${NSMBWNX_NAME}" AUTHOR "${NSMBWNX_AUTHOR}" VERSION "${NSMBWNX_VERSION}")
nx_create_nro(nsmbw NACP nsmbw.nacp)
