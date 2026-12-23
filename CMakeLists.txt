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

include(cmake/EmbedBinary.cmake)

embed_binary(${CMAKE_CURRENT_SOURCE_DIR}/shaders/clear_v.gxp vgx_clear_v_gxp ${CMAKE_CURRENT_BINARY_DIR}/clear_v_gxp.c)
embed_binary(${CMAKE_CURRENT_SOURCE_DIR}/shaders/clear_f.gxp vgx_clear_f_gxp ${CMAKE_CURRENT_BINARY_DIR}/clear_f_gxp.c)
# vgx2d's shaders, built from shaders/vgx2d_*.cg by tools/vcg.
embed_binary(${CMAKE_CURRENT_SOURCE_DIR}/shaders/vgx2d_v.gxp vgx2d_v_gxp ${CMAKE_CURRENT_BINARY_DIR}/vgx2d_v_gxp.c)
embed_binary(${CMAKE_CURRENT_SOURCE_DIR}/shaders/vgx2d_f.gxp vgx2d_f_gxp ${CMAKE_CURRENT_BINARY_DIR}/vgx2d_f_gxp.c)

add_library(vgx STATIC
  src/vgx_core.c
  src/vgx_mem.c
  src/vgx_program.c
  src/vgx_texture.c
  src/vgx_draw.c
  src/vgx_test.c
  src/vgx_2d.c
  src/vgx_font8x16.c
  src/vgx_math.c
  src/vgx_math_neon.c
  src/vgx_math_neon_asm.S
  ${CMAKE_CURRENT_BINARY_DIR}/clear_v_gxp.c
  ${CMAKE_CURRENT_BINARY_DIR}/clear_f_gxp.c
  ${CMAKE_CURRENT_BINARY_DIR}/vgx2d_v_gxp.c
  ${CMAKE_CURRENT_BINARY_DIR}/vgx2d_f_gxp.c
)
target_include_directories(vgx
  PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_options(vgx PRIVATE "$<$<COMPILE_LANGUAGE:C>:-O2;-Wall;-Wextra;-std=gnu11>")

install(TARGETS vgx ARCHIVE DESTINATION lib)
install(FILES include/vgx.h include/vgx2d.h include/vgx_math.h include/vgx_test.h DESTINATION include)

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
endif()
