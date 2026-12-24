# gxptool is a host tool (runs on your PC, not on the Vita).
# Build it on its own, without the VitaSDK toolchain:
#   cmake -S tools/gxptool -B build-gxptool && cmake --build build-gxptool
#   ctest --test-dir build-gxptool
cmake_minimum_required(VERSION 3.16)
project(gxptool C)

add_executable(gxptool gxp.c usse.c gxptext.c shortform.c eval.c main.c)
set_target_properties(gxptool PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
if(NOT MSVC)
  target_compile_options(gxptool PRIVATE -Wall -Wextra -pedantic)
  target_link_libraries(gxptool m)
endif()

enable_testing()
set(GXP_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(VITA2D_SHADERS
  ${CMAKE_CURRENT_SOURCE_DIR}/testdata/vita2d/clear_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/testdata/vita2d/clear_f.gxp
  ${GXP_ROOT}/examples/cube/shaders/color_v.gxp
  ${GXP_ROOT}/examples/cube/shaders/color_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/testdata/vita2d/texture_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/testdata/vita2d/texture_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/testdata/vita2d/texture_tint_f.gxp)
# phase 1: parse and lay out again
add_test(NAME roundtrip_vita2d COMMAND gxptool roundtrip ${VITA2D_SHADERS})
# phase 2: disassemble to text, assemble the text, compare bytes
add_test(NAME textcheck_vita2d COMMAND gxptool textcheck ${VITA2D_SHADERS})
# test corpus: shaders from other open projects (see testdata/*/SOURCES.md)
file(GLOB CORPUS_SHADERS
  ${CMAKE_CURRENT_SOURCE_DIR}/testdata/sdl/*.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/testdata/classicube/*.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/testdata/imgui-vita2d/*.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/testdata/retroarch-vita/*.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/testdata/vita-shader-collection/*.gxp)
add_test(NAME roundtrip_corpus COMMAND gxptool roundtrip ${CORPUS_SHADERS})
add_test(NAME textcheck_corpus COMMAND gxptool textcheck ${CORPUS_SHADERS})
# the hand-edited test shader assembles to the file shipped next to it
add_test(NAME asm_color_swap COMMAND gxptool asm
  ${GXP_ROOT}/examples/cube/shaders/color_swap_f.gxasm ${CMAKE_CURRENT_BINARY_DIR}/color_swap_f.gxp)
add_test(NAME asm_color_swap_matches COMMAND ${CMAKE_COMMAND} -E compare_files
  ${GXP_ROOT}/examples/cube/shaders/color_swap_f.gxp ${CMAKE_CURRENT_BINARY_DIR}/color_swap_f.gxp)
set_tests_properties(asm_color_swap_matches PROPERTIES DEPENDS asm_color_swap)

# Shader test pack: every t_*.gxasm must assemble to the .gxp shipped next
# to it, and that .gxp must disassemble and assemble back byte for byte.
file(GLOB SHADERTEST_SOURCES ${GXP_ROOT}/examples/shadertest/shaders/t_*.gxasm)
foreach(src ${SHADERTEST_SOURCES})
  get_filename_component(stem ${src} NAME_WE)
  add_test(NAME asm_${stem} COMMAND gxptool asm ${src} ${CMAKE_CURRENT_BINARY_DIR}/${stem}.gxp)
  add_test(NAME asm_${stem}_matches COMMAND ${CMAKE_COMMAND} -E compare_files
    ${GXP_ROOT}/examples/shadertest/shaders/${stem}.gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}.gxp)
  set_tests_properties(asm_${stem}_matches PROPERTIES DEPENDS asm_${stem})
  add_test(NAME textcheck_${stem} COMMAND gxptool textcheck ${GXP_ROOT}/examples/shadertest/shaders/${stem}.gxp)
endforeach()

# Short form (written from scratch): each short/*.gxs must assemble to its
# reference file with every byte equal except the two GUIDs (ours are our
# own hashes); expand and asm must agree.
set(SHORT_PAIRS
  ${CMAKE_CURRENT_SOURCE_DIR}/short/clear_v.gxs ${CMAKE_CURRENT_SOURCE_DIR}/testdata/vita2d/clear_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/short/clear_f.gxs ${CMAKE_CURRENT_SOURCE_DIR}/testdata/vita2d/clear_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/short/color_v.gxs ${GXP_ROOT}/examples/cube/shaders/color_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/short/color_f.gxs ${GXP_ROOT}/examples/cube/shaders/color_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/short/texture_v.gxs ${CMAKE_CURRENT_SOURCE_DIR}/testdata/vita2d/texture_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/short/texture_f.gxs ${CMAKE_CURRENT_SOURCE_DIR}/testdata/vita2d/texture_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/short/texture_tint_f.gxs ${CMAKE_CURRENT_SOURCE_DIR}/testdata/vita2d/texture_tint_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/short/sdl_color_v.gxs ${CMAKE_CURRENT_SOURCE_DIR}/testdata/sdl/color_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/short/sdl_texture_f.gxs ${CMAKE_CURRENT_SOURCE_DIR}/testdata/sdl/texture_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/short/classicube_textured_exp_f.gxs ${CMAKE_CURRENT_SOURCE_DIR}/testdata/classicube/textured_exp_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/short/sharp_bilinear_simple_f.gxs ${CMAKE_CURRENT_SOURCE_DIR}/testdata/vita-shader-collection/sharp_bilinear_simple_f.gxp)
add_test(NAME shortcheck COMMAND gxptool shortcheck ${SHORT_PAIRS})

# Shader test pack, short-form shaders: each t_*.gxs assembles to the .gxp
# shipped next to it, and that .gxp survives the text round trip.
file(GLOB SHADERTEST_SHORT ${GXP_ROOT}/examples/shadertest/shaders/t_*.gxs)
foreach(src ${SHADERTEST_SHORT})
  get_filename_component(stem ${src} NAME_WE)
  add_test(NAME asm_${stem} COMMAND gxptool asm ${src} ${CMAKE_CURRENT_BINARY_DIR}/${stem}.gxp)
  add_test(NAME asm_${stem}_matches COMMAND ${CMAKE_COMMAND} -E compare_files
    ${GXP_ROOT}/examples/shadertest/shaders/${stem}.gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}.gxp)
  set_tests_properties(asm_${stem}_matches PROPERTIES DEPENDS asm_${stem})
  add_test(NAME textcheck_${stem} COMMAND gxptool textcheck ${GXP_ROOT}/examples/shadertest/shaders/${stem}.gxp)
endforeach()

# vcg test pack: the hand-written short-form shaders (vertex shader and the
# run 6 probe) assemble to the .gxp files shipped next to them.
file(GLOB VCGTEST_SHORT ${GXP_ROOT}/examples/vcgtest/shaders/*.gxs)
foreach(src ${VCGTEST_SHORT})
  get_filename_component(stem ${src} NAME_WE)
  add_test(NAME asm_vcgtest_${stem} COMMAND gxptool asm ${src} ${CMAKE_CURRENT_BINARY_DIR}/vcgtest_${stem}.gxp)
  add_test(NAME asm_vcgtest_${stem}_matches COMMAND ${CMAKE_COMMAND} -E compare_files
    ${GXP_ROOT}/examples/vcgtest/shaders/${stem}.gxp ${CMAKE_CURRENT_BINARY_DIR}/vcgtest_${stem}.gxp)
  set_tests_properties(asm_vcgtest_${stem}_matches PROPERTIES DEPENDS asm_vcgtest_${stem})
endforeach()

# Host evaluator (eval.c, milestone 2 of the shader language plan). Every
# fragment shader it models runs; the problems it models are found; two
# programs that behave the same compare equal, and changed ones don't.
set(TD ${CMAKE_CURRENT_SOURCE_DIR}/testdata)
set(ET ${CMAKE_CURRENT_SOURCE_DIR}/evaltests)
file(GLOB VCGTEST_GXP ${GXP_ROOT}/examples/vcgtest/shaders/v_*.gxp)
add_test(NAME eval_modeled COMMAND gxptool eval
  ${GXP_ROOT}/examples/cube/shaders/color_f.gxp ${TD}/vita2d/texture_f.gxp ${TD}/vita2d/texture_tint_f.gxp
  ${TD}/sdl/color_f.gxp ${TD}/sdl/clear_f.gxp ${TD}/sdl/texture_f.gxp ${TD}/imgui-vita2d/imgui_f_cg.gxp
  ${TD}/retroarch-vita/color_f.gxp ${TD}/retroarch-vita/texture_f.gxp ${TD}/retroarch-vita/texture_tint_f.gxp
  ${TD}/classicube/colored_none_f.gxp ${TD}/classicube/textured_none_f.gxp
  ${VCGTEST_GXP} ${ET}/tint.gxs ${ET}/tint_other.gxs ${ET}/sub.gxs ${ET}/swizzle.gxs)
# run 6's texcoord shader (no nop after phas) streaked on hardware
add_test(NAME eval_hazard_run6 COMMAND gxptool eval ${GXP_ROOT}/examples/vcgtest/shaders/run6/r6_v_texcoord_f.gxp)
add_test(NAME eval_hazard_nonop COMMAND gxptool eval ${ET}/tint_nonop.gxs)
add_test(NAME eval_unset COMMAND gxptool eval ${ET}/tint_unset.gxs)
# run 1, test 5: .z and .w of an f32 src2 outside i0-i3 read 0
add_test(NAME eval_zw_rule COMMAND gxptool eval --allow-hazards ${GXP_ROOT}/examples/shadertest/shaders/t_zw_src2_f.gxp)
add_test(NAME evalcmp_same COMMAND gxptool evalcmp ${ET}/tint.gxs ${ET}/tint_other.gxs)
add_test(NAME evalcmp_s1mod COMMAND gxptool evalcmp ${ET}/sub.gxs ${ET}/sub_nomod.gxs)
add_test(NAME evalcmp_swizzle COMMAND gxptool evalcmp ${ET}/swizzle.gxs ${ET}/swizzle_perm.gxs)
set_tests_properties(eval_hazard_run6 eval_hazard_nonop PROPERTIES PASS_REGULAR_EXPRESSION "scheduling hazard")
set_tests_properties(eval_unset PROPERTIES PASS_REGULAR_EXPRESSION "which nothing wrote")
set_tests_properties(eval_zw_rule PROPERTIES PASS_REGULAR_EXPRESSION "the hardware reads 0 there")
set_tests_properties(evalcmp_s1mod evalcmp_swizzle PROPERTIES PASS_REGULAR_EXPRESSION "DIFF  seed 1 ")
# gxptool asm refuses the run 6 hazard (a value left in i0-i3 by the first
# instruction, with no nop nosched after phas)
add_test(NAME asm_sched_refused COMMAND gxptool asm ${ET}/tint_nonop.gxs ${CMAKE_CURRENT_BINARY_DIR}/tint_nonop.gxp)
set_tests_properties(asm_sched_refused PROPERTIES PASS_REGULAR_EXPRESSION "put \"nop nosched\" after phas")
# a phase entry that is not a phas crashed the GPU in hardware run 21
add_test(NAME asm_phase_entry_refused COMMAND gxptool asm ${ET}/bad_phase_entry.gxasm ${CMAKE_CURRENT_BINARY_DIR}/bad_phase_entry.gxp)
set_tests_properties(asm_phase_entry_refused PROPERTIES PASS_REGULAR_EXPRESSION "which is not a phas")
# a kill without 0x0000e000 in its control register lost every kept pixel in run 21
add_test(NAME kill_control_build COMMAND gxptool asm ${ET}/kill_no_control.gxasm ${CMAKE_CURRENT_BINARY_DIR}/kill_no_control.gxp)
add_test(NAME kill_control_refused COMMAND gxptool eval ${CMAKE_CURRENT_BINARY_DIR}/kill_no_control.gxp)
set_tests_properties(kill_control_refused PROPERTIES DEPENDS kill_control_build PASS_REGULAR_EXPRESSION "not 0x0000e000")

# Vertex programs (milestone 3): the 14 Sony vertex shaders it models run,
# secondary programs included; smlsi (in the other three) is refused.
add_test(NAME eval_vertex COMMAND gxptool eval
  ${TD}/vita2d/texture_v.gxp ${TD}/sdl/clear_v.gxp ${TD}/sdl/color_v.gxp
  ${TD}/retroarch-vita/color_v.gxp ${TD}/retroarch-vita/texture_v.gxp
  ${TD}/classicube/colored_v.gxp ${TD}/classicube/textured_v.gxp ${TD}/classicube/offset_v.gxp
  ${TD}/vita-shader-collection/fxaa_v.gxp ${TD}/vita-shader-collection/lcd3x_v.gxp
  ${TD}/vita-shader-collection/sharp_bilinear_v.gxp ${TD}/vita-shader-collection/sharp_bilinear_simple_v.gxp
  ${TD}/vita-shader-collection/xbr_2x_fast_v.gxp ${TD}/vita-shader-collection/xbr_2x_noblend_v.gxp
  ${GXP_ROOT}/examples/vcgvert/shaders/x_math_v.gxp ${GXP_ROOT}/examples/vcgvert/shaders/run11/p_frc_i1_v.gxp
  ${GXP_ROOT}/examples/vcgvert/shaders/run10/p_rcp_attr_v.gxp)
add_test(NAME eval_vertex_smlsi COMMAND gxptool eval ${TD}/sdl/texture_v.gxp)
set_tests_properties(eval_vertex_smlsi PROPERTIES PASS_REGULAR_EXPRESSION "not modeled: smlsi")
# i3: the only shaders that used it (run 10's MATH shader, a probe) read back
# wrong values on hardware in runs 10 and 11; refused
add_test(NAME eval_i3 COMMAND gxptool eval ${GXP_ROOT}/examples/vcgvert/shaders/run10/r10_x_math_v.gxp)
set_tests_properties(eval_i3 PROPERTIES PASS_REGULAR_EXPRESSION "uses i3")
# the run 10 and 11 short-form probes still assemble to their committed .gxp
add_test(NAME shortcheck_run10 COMMAND gxptool shortcheck
  ${GXP_ROOT}/examples/vcgvert/shaders/run10/p_rcp_attr_v.gxs ${GXP_ROOT}/examples/vcgvert/shaders/run10/p_rcp_attr_v.gxp
  ${GXP_ROOT}/examples/vcgvert/shaders/run10/p_frc_lit_v.gxs ${GXP_ROOT}/examples/vcgvert/shaders/run10/p_frc_lit_v.gxp
  ${GXP_ROOT}/examples/vcgvert/shaders/run11/p_i3_copy_v.gxs ${GXP_ROOT}/examples/vcgvert/shaders/run11/p_i3_copy_v.gxp
  ${GXP_ROOT}/examples/vcgvert/shaders/run11/p_i2_copy_v.gxs ${GXP_ROOT}/examples/vcgvert/shaders/run11/p_i2_copy_v.gxp
  ${GXP_ROOT}/examples/vcgvert/shaders/run11/p_frc_i1_v.gxs ${GXP_ROOT}/examples/vcgvert/shaders/run11/p_frc_i1_v.gxp)
