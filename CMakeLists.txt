cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()

project(vgx C ASM)

option(VGX_BUILD_EXAMPLES "Build the example apps" ON)
# Frame timing, draw counts and an on-screen overlay (vgxProfileGet,
# vgxProfileShowOverlay). Off: the draw path has no profiling code at all.
option(VGX_PROFILE "Build the profiler into vgx" OFF)

include(cmake/EmbedBinary.cmake)

embed_binary(${CMAKE_CURRENT_SOURCE_DIR}/shaders/vgx_clear_v.gxp vgx_clear_v_gxp ${CMAKE_CURRENT_BINARY_DIR}/vgx_clear_v_gxp.c)
embed_binary(${CMAKE_CURRENT_SOURCE_DIR}/shaders/vgx_clear_f.gxp vgx_clear_f_gxp ${CMAKE_CURRENT_BINARY_DIR}/vgx_clear_f_gxp.c)
# vgx2d's shaders, built from shaders/vgx2d_*.cg by tools/vcg.
embed_binary(${CMAKE_CURRENT_SOURCE_DIR}/shaders/vgx2d_v.gxp vgx2d_v_gxp ${CMAKE_CURRENT_BINARY_DIR}/vgx2d_v_gxp.c)
embed_binary(${CMAKE_CURRENT_SOURCE_DIR}/shaders/vgx2d_f.gxp vgx2d_f_gxp ${CMAKE_CURRENT_BINARY_DIR}/vgx2d_f_gxp.c)
# The optional splash screen's shaders, built from shaders/vgx_splash_*.cg by tools/vcg.
embed_binary(${CMAKE_CURRENT_SOURCE_DIR}/shaders/vgx_splash_v.gxp vgx_splash_v_gxp ${CMAKE_CURRENT_BINARY_DIR}/vgx_splash_v_gxp.c)
embed_binary(${CMAKE_CURRENT_SOURCE_DIR}/shaders/vgx_splash_f.gxp vgx_splash_f_gxp ${CMAKE_CURRENT_BINARY_DIR}/vgx_splash_f_gxp.c)

set(VGX_SOURCES
  src/vgx_core.c
  src/vgx_mem.c
  src/vgx_program.c
  src/vgx_texture.c
  src/vgx_draw.c
  src/vgx_profile.c
  src/vgx_test.c
  src/vgx_2d.c
  src/vgx_font8x16.c
  src/vgx_math.c
  src/vgx_math_neon.c
  src/vgx_math_neon_asm.S
  src/vgx_splash.c
  src/vgx_splash_pose.c
  ${CMAKE_CURRENT_BINARY_DIR}/vgx_clear_v_gxp.c
  ${CMAKE_CURRENT_BINARY_DIR}/vgx_clear_f_gxp.c
  ${CMAKE_CURRENT_BINARY_DIR}/vgx2d_v_gxp.c
  ${CMAKE_CURRENT_BINARY_DIR}/vgx2d_f_gxp.c
  ${CMAKE_CURRENT_BINARY_DIR}/vgx_splash_v_gxp.c
  ${CMAKE_CURRENT_BINARY_DIR}/vgx_splash_f_gxp.c
)
add_library(vgx STATIC ${VGX_SOURCES})
target_include_directories(vgx
  PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
if(VGX_PROFILE)
  target_compile_definitions(vgx PRIVATE VGX_PROFILE=1)
endif()
target_compile_options(vgx PRIVATE "$<$<COMPILE_LANGUAGE:C>:-O2;-Wall;-Wextra;-std=gnu11>")
# What every game linking vgx needs: GXM, the display, the controller (the
# start-up splash's skip buttons) and the maths library.
target_link_libraries(vgx INTERFACE SceGxm_stub SceDisplay_stub SceCtrl_stub m)

# vgx with the profiler built in, for test packs that read its numbers.
if(VGX_BUILD_EXAMPLES)
  add_library(vgx_prof STATIC ${VGX_SOURCES})
  target_include_directories(vgx_prof
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
  )
  target_compile_definitions(vgx_prof PRIVATE VGX_PROFILE=1)
  target_compile_options(vgx_prof PRIVATE "$<$<COMPILE_LANGUAGE:C>:-O2;-Wall;-Wextra;-std=gnu11>")
  target_link_libraries(vgx_prof INTERFACE SceGxm_stub SceDisplay_stub SceCtrl_stub m)
endif()

install(TARGETS vgx ARCHIVE DESTINATION lib)
install(FILES include/vgx.h include/vgx2d.h include/vgx_math.h include/vgx_splash.h include/vgx_test.h DESTINATION include)

if(VGX_BUILD_EXAMPLES)
  add_subdirectory(examples/cube)
  add_subdirectory(examples/shadertest)
  add_subdirectory(examples/stage2)
  add_subdirectory(examples/rtt)
  add_subdirectory(examples/vcgtest)
  add_subdirectory(examples/vcgvert)
  add_subdirectory(examples/bench)
  add_subdirectory(examples/sprite2d)
  add_subdirectory(examples/vcgflow)
  add_subdirectory(examples/mathtest)
  add_subdirectory(examples/perftest)
  add_subdirectory(examples/splash)
endif()
