# Host tests of vgx's draw path, built with the host compiler against
# VitaSDK's headers and stand-in GXM functions.
#   cmake -S tests/host -B build-host -DVITASDK=$VITASDK
#   cmake --build build-host && ctest --test-dir build-host
cmake_minimum_required(VERSION 3.10)
project(vgx_host_tests C)

if(NOT VITASDK)
  set(VITASDK $ENV{VITASDK})
endif()
if(NOT VITASDK)
  message(FATAL_ERROR "Set VITASDK (only its headers are used)")
endif()

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
function(host_test name)
  add_executable(${name} ${ARGN} standins.c)
  target_include_directories(${name} PRIVATE
    ${ROOT}/include ${ROOT}/src ${VITASDK}/arm-vita-eabi/include)
  target_compile_options(${name} PRIVATE -std=gnu11 -Wall -Wextra -fsanitize=address,undefined)
  target_link_options(${name} PRIVATE -fsanitize=address,undefined)
  target_link_libraries(${name} m)
endfunction()

enable_testing()

host_test(draw_state_test draw_state_test.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c)
add_test(NAME draw_state COMMAND draw_state_test)

# Draw batching and the uniform skip: batched and plain runs give the
# same triangles; which draws upload uniforms.
host_test(batch_test batch_test.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c ${ROOT}/src/vgx_texture.c)
add_test(NAME batch COMMAND batch_test)

# vgx2d on the real draw path, with the real default font data.
host_test(sprite2d_test sprite2d_test.c
  ${ROOT}/src/vgx_2d.c ${ROOT}/src/vgx_font8x16.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c ${ROOT}/src/vgx_texture.c)
add_test(NAME sprite2d COMMAND sprite2d_test)

# The 2D test pack itself (examples/sprite2d/main.c) on a software
# stand-in for the GPU (sim2d.c): checks the pack's own expectations.
add_executable(sim2d_sprite2d ${ROOT}/examples/sprite2d/main.c sim2d.c
  ${ROOT}/src/vgx_2d.c ${ROOT}/src/vgx_font8x16.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c ${ROOT}/src/vgx_texture.c)
target_include_directories(sim2d_sprite2d PRIVATE
  ${ROOT}/include ${ROOT}/src ${VITASDK}/arm-vita-eabi/include)
target_compile_options(sim2d_sprite2d PRIVATE -std=gnu11 -Wall -Wno-unused-parameter -fsanitize=address,undefined)
target_link_options(sim2d_sprite2d PRIVATE -fsanitize=address,undefined)
target_link_libraries(sim2d_sprite2d m)
add_test(NAME sim2d_sprite2d COMMAND sim2d_sprite2d)

# The vcg M4 test pack (examples/vcgflow/main.c) with its real shaders run
# per pixel on gxptool's host evaluator (simflow.c): checks the pack's own
# expectations against the compiled shaders.
set(GXPTOOL ${ROOT}/tools/gxptool)
set(FLOW_GXP)
file(GLOB FLOW_SHADERS ${ROOT}/examples/vcgflow/shaders/*.gxp ${ROOT}/examples/vcgflow/shaders/probes/*.gxp)
list(APPEND FLOW_SHADERS ${GXPTOOL}/testdata/sdl/texture_f.gxp ${GXPTOOL}/testdata/classicube/textured_alpha_none_f.gxp)
foreach(gxp ${FLOW_SHADERS})
  get_filename_component(stem ${gxp} NAME_WE)
  set(out ${CMAKE_CURRENT_BINARY_DIR}/flow_${stem}_gxp.c)
  file(READ ${gxp} hex HEX)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," hex "${hex}")
  file(WRITE ${out} "const unsigned char ${stem}_gxp[] __attribute__((aligned(16))) = {${hex}};\n")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${gxp})
  list(APPEND FLOW_GXP ${out})
endforeach()
# gxptool's code built without VitaSDK's headers (it uses the host's libc).
add_library(flow_gxptool STATIC ${GXPTOOL}/gxp.c ${GXPTOOL}/usse.c ${GXPTOOL}/gxptext.c ${GXPTOOL}/eval.c)
target_compile_options(flow_gxptool PRIVATE -std=c99 -O2)
add_executable(simflow_vcgflow ${ROOT}/examples/vcgflow/main.c simflow.c ${FLOW_GXP})
target_include_directories(simflow_vcgflow PRIVATE
  ${ROOT}/include ${GXPTOOL} ${VITASDK}/arm-vita-eabi/include)
target_compile_definitions(simflow_vcgflow PRIVATE REPEATS=2 REPEATS_FULL=1)
target_compile_options(simflow_vcgflow PRIVATE -std=gnu11 -O2 -Wall -Wno-unused-parameter)
target_link_libraries(simflow_vcgflow flow_gxptool m)
add_test(NAME simflow_vcgflow COMMAND simflow_vcgflow)
# Every counted test must pass; the evaluator refuses probes 20 and 21 (kill
# u27_0 values not confirmed on hardware), which then show as not run.
set_tests_properties(simflow_vcgflow PROPERTIES
  PASS_REGULAR_EXPRESSION "DONE: 18 of 18 passed"
  FAIL_REGULAR_EXPRESSION "pixels wrong|FAIL on the result frame")

# The maths test pack's checks (examples/mathtest/mathcheck.c) on this PC:
# the C versions only.
add_executable(mathcheck_host mathcheck_main.c ${ROOT}/examples/mathtest/mathcheck.c
  ${ROOT}/src/vgx_math.c ${ROOT}/src/vgx_math_neon.c)
target_include_directories(mathcheck_host PRIVATE ${ROOT}/include ${ROOT}/src ${ROOT}/examples/mathtest)
target_compile_options(mathcheck_host PRIVATE -std=gnu11 -O2 -Wall -Wextra -fsanitize=address,undefined)
target_link_options(mathcheck_host PRIVATE -fsanitize=address,undefined)
target_link_libraries(mathcheck_host m)
add_test(NAME mathcheck_host COMMAND mathcheck_host)

# The same checks built for ARMv7 with NEON and run on qemu-arm's Cortex-A9,
# so the NEON versions (intrinsics and vgx_math_neon_asm.S) run too. Needs
# an arm-linux-gnueabihf cross compiler and qemu-arm (Debian and Ubuntu:
# gcc-arm-linux-gnueabihf, qemu-user); skipped when either is missing.
find_program(ARM_LINUX_CC arm-linux-gnueabihf-gcc)
find_program(QEMU_ARM qemu-arm)
if(ARM_LINUX_CC AND QEMU_ARM)
  set(MC_SRC ${CMAKE_CURRENT_SOURCE_DIR}/mathcheck_main.c ${ROOT}/examples/mathtest/mathcheck.c
    ${ROOT}/src/vgx_math.c ${ROOT}/src/vgx_math_neon.c ${ROOT}/src/vgx_math_neon_asm.S)
  add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/mathcheck_arm
    COMMAND ${ARM_LINUX_CC} -std=gnu11 -O2 -Wall -Wextra -Wno-format-truncation
      -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -static
      -I${ROOT}/include -I${ROOT}/src -I${ROOT}/examples/mathtest
      ${MC_SRC} -lm -o ${CMAKE_CURRENT_BINARY_DIR}/mathcheck_arm
    DEPENDS ${MC_SRC} ${ROOT}/include/vgx_math.h ${ROOT}/src/vgx_math_internal.h
      ${ROOT}/examples/mathtest/mathcheck.h
    VERBATIM)
  add_custom_target(mathcheck_arm_build ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/mathcheck_arm)
  add_test(NAME mathcheck_neon_qemu COMMAND ${QEMU_ARM} -cpu cortex-a9 ${CMAKE_CURRENT_BINARY_DIR}/mathcheck_arm)
  set_tests_properties(mathcheck_neon_qemu PROPERTIES
    PASS_REGULAR_EXPRESSION "public functions use neon"
    FAIL_REGULAR_EXPRESSION "FAIL")
else()
  message(STATUS "arm-linux-gnueabihf-gcc or qemu-arm not found: NEON maths checks skipped")
endif()
