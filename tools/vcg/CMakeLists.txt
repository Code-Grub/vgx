# vcg is a host tool (runs on your PC, not on the Vita). It shares
# gxptool's GXP code to check and write its output. Build it on its own,
# without the VitaSDK toolchain:
#   cmake -S tools/vcg -B build-vcg && cmake --build build-vcg
#   ctest --test-dir build-vcg
cmake_minimum_required(VERSION 3.16)
project(vcg C)

set(GXPTOOL_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../gxptool)
add_executable(vcg main.c pp.c parse.c gen.c ref.c
  ${GXPTOOL_DIR}/gxp.c ${GXPTOOL_DIR}/usse.c ${GXPTOOL_DIR}/gxptext.c ${GXPTOOL_DIR}/shortform.c ${GXPTOOL_DIR}/eval.c)
set_target_properties(vcg PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
if(NOT MSVC)
  target_compile_options(vcg PRIVATE -Wall -Wextra -pedantic)
  target_link_libraries(vcg m)
endif()

enable_testing()
set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(TD ${GXPTOOL_DIR}/testdata)
set(TG ${CMAKE_CURRENT_SOURCE_DIR}/tests/targets)

# M1 targets: Sony-compiled shaders rewritten as Cg. vcg's output must equal
# each reference in every byte except the two GUIDs.
set(TARGET_PAIRS
  vita2d_color_f ${ROOT}/examples/cube/shaders/color_f.gxp
  vita2d_texture_f ${TD}/vita2d/texture_f.gxp
  vita2d_texture_tint_f ${TD}/vita2d/texture_tint_f.gxp
  sdl_color_f ${TD}/sdl/color_f.gxp
  sdl_clear_f ${TD}/sdl/clear_f.gxp
  sdl_texture_f ${TD}/sdl/texture_f.gxp
  imgui_f ${TD}/imgui-vita2d/imgui_f_cg.gxp
  retroarch_color_f ${TD}/retroarch-vita/color_f.gxp
  retroarch_texture_f ${TD}/retroarch-vita/texture_f.gxp
  retroarch_texture_tint_f ${TD}/retroarch-vita/texture_tint_f.gxp)
list(LENGTH TARGET_PAIRS n)
math(EXPR last "${n} - 1")
foreach(i RANGE 0 ${last} 2)
  math(EXPR j "${i} + 1")
  list(GET TARGET_PAIRS ${i} stem)
  list(GET TARGET_PAIRS ${j} ref)
  add_test(NAME target_${stem} COMMAND vcg ${TG}/${stem}.cg --check ${ref})
  # milestone 2: Sony's shader, vcg's and the Cg source give the same
  # outputs on 1000 random inputs (gxptool's host evaluator, ref.c)
  add_test(NAME same_${stem} COMMAND vcg ${TG}/${stem}.cg --same ${ref})
endforeach()

# M3 vertex targets: every redistributable Sony vertex shader in the test
# set, rewritten as Cg (tests/vtargets). Five come out equal to Sony's file
# except the GUIDs (vtarget_*); every one behaves as the Cg source on the
# host evaluator (vsame_*: and as Sony's file, where the evaluator runs it).
set(VT ${CMAKE_CURRENT_SOURCE_DIR}/tests/vtargets)
set(VTARGET_EQUAL
  classicube_colored_v ${TD}/classicube/colored_v.gxp
  classicube_textured_v ${TD}/classicube/textured_v.gxp
  classicube_offset_v ${TD}/classicube/offset_v.gxp
  retroarch_color_v ${TD}/retroarch-vita/color_v.gxp
  retroarch_texture_v ${TD}/retroarch-vita/texture_v.gxp)
set(VTARGET_SAME
  ${VTARGET_EQUAL}
  vita2d_texture_v ${TD}/vita2d/texture_v.gxp
  sdl_clear_v ${TD}/sdl/clear_v.gxp
  sdl_color_v ${TD}/sdl/color_v.gxp
  lcd3x_v ${TD}/vita-shader-collection/lcd3x_v.gxp
  sharp_bilinear_v ${TD}/vita-shader-collection/sharp_bilinear_v.gxp
  sharp_bilinear_simple_v ${TD}/vita-shader-collection/sharp_bilinear_simple_v.gxp
  fxaa_v ${TD}/vita-shader-collection/fxaa_v.gxp
  xbr_2x_noblend_v ${TD}/vita-shader-collection/xbr_2x_noblend_v.gxp
  xbr_2x_fast_v ${TD}/vita-shader-collection/xbr_2x_fast_v.gxp)
foreach(pairs VTARGET_EQUAL VTARGET_SAME)
  list(LENGTH ${pairs} n)
  math(EXPR last "${n} - 1")
  foreach(i RANGE 0 ${last} 2)
    math(EXPR j "${i} + 1")
    list(GET ${pairs} ${i} stem)
    list(GET ${pairs} ${j} ref)
    if(pairs STREQUAL "VTARGET_EQUAL")
      add_test(NAME vtarget_${stem} COMMAND vcg ${VT}/${stem}.cg --check ${ref})
    else()
      add_test(NAME vsame_${stem} COMMAND vcg ${VT}/${stem}.cg --same ${ref})
    endif()
  endforeach()
endforeach()
# Sony's files of these three move outputs with smlsi repeats, which the
# evaluator does not model: vcg's shader is checked against the Cg source.
foreach(stem sdl_texture_v imgui_v retroarch_texture_tint_v)
  add_test(NAME veval_${stem} COMMAND vcg ${VT}/${stem}.cg --eval)
endforeach()

# M4 targets (tests/m4targets): Sony-compiled shaders that compare, discard,
# fog with exp or read textures at computed coordinates, written as Cg. Each
# must behave as its Cg source on the host evaluator (m4eval_*); where the
# evaluator runs Sony's file too, all three agree (m4same_*). Since the
# run 19 fix the evaluator runs Sony's alpha test (sop2m, tst.fpsub.u8) and
# vcg uses the same form, so the alpha shaders are compared too. Sony's
# other files use instructions the evaluator doesn't model (dual issue for
# exp fog, f16 constants).
set(M4 ${CMAKE_CURRENT_SOURCE_DIR}/tests/m4targets)
file(GLOB M4_SRC ${M4}/*.cg)
foreach(src ${M4_SRC})
  get_filename_component(stem ${src} NAME_WE)
  add_test(NAME m4eval_${stem} COMMAND vcg ${src} --eval)
endforeach()
foreach(stem colored_none_f colored_linear_f textured_none_f textured_linear_f colored_alpha_none_f
             colored_alpha_exp_f textured_alpha_none_f textured_alpha_linear_f)
  add_test(NAME m4same_classicube_${stem} COMMAND vcg ${M4}/classicube_${stem}.cg --same ${TD}/classicube/${stem}.gxp)
endforeach()

# Features: each tests/features/*.cg must compile to tests/expected/*.gxs.
file(GLOB FEATURES ${CMAKE_CURRENT_SOURCE_DIR}/tests/features/*.cg)
foreach(src ${FEATURES})
  get_filename_component(stem ${src} NAME_WE)
  add_test(NAME feature_${stem} COMMAND vcg ${src} -o ${CMAKE_CURRENT_BINARY_DIR}/${stem}.gxs)
  add_test(NAME feature_${stem}_matches COMMAND ${CMAKE_COMMAND} -E compare_files --ignore-eol
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/expected/${stem}.gxs ${CMAKE_CURRENT_BINARY_DIR}/${stem}.gxs)
  set_tests_properties(feature_${stem}_matches PROPERTIES DEPENDS feature_${stem})
  add_test(NAME eval_${stem} COMMAND vcg ${src} --eval)
endforeach()

# Errors: each tests/errors/*.cg must fail with the message named on its
# first line ("// expect: ...").
file(GLOB ERRORS ${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/*.cg)
foreach(src ${ERRORS})
  get_filename_component(stem ${src} NAME_WE)
  file(STRINGS ${src} first LIMIT_COUNT 1)
  string(REGEX REPLACE "^// expect: " "" want "${first}")
  string(REGEX REPLACE "([][+.*()^$?|\\\\])" "\\\\\\1" want "${want}")
  add_test(NAME error_${stem} COMMAND vcg ${src})
  set_tests_properties(error_${stem} PROPERTIES PASS_REGULAR_EXPRESSION "${want}")
endforeach()

# The Vita test pack's shaders (examples/vcgtest/shaders) are committed as
# .gxp files; vcg must still build each one byte for byte.
file(GLOB PACK ${ROOT}/examples/vcgtest/shaders/v_*.cg)
foreach(src ${PACK})
  get_filename_component(stem ${src} NAME_WE)
  get_filename_component(dir ${src} DIRECTORY)
  add_test(NAME pack_${stem} COMMAND vcg ${src} --check ${dir}/${stem}.gxp)
  add_test(NAME eval_${stem} COMMAND vcg ${src} --eval)
endforeach()

# The vertex test pack (examples/vcgvert/shaders): its own shaders, and the
# rebuilt test-set vertex shaders (sources in tests/vtargets), committed as
# .gxp files; vcg must still build each one byte for byte.
set(VPACK ${ROOT}/examples/vcgvert/shaders)
file(GLOB VPACK_SRC ${VPACK}/*.cg)
foreach(src ${VPACK_SRC})
  get_filename_component(stem ${src} NAME_WE)
  add_test(NAME vpack_${stem} COMMAND vcg ${src} --check ${VPACK}/${stem}.gxp)
  add_test(NAME veval_pack_${stem} COMMAND vcg ${src} --eval)
endforeach()
file(GLOB VTARGET_SRC ${CMAKE_CURRENT_SOURCE_DIR}/tests/vtargets/*.cg)
foreach(src ${VTARGET_SRC})
  get_filename_component(stem ${src} NAME_WE)
  add_test(NAME vpack_${stem} COMMAND vcg ${src} --check ${VPACK}/${stem}.gxp)
endforeach()

# The M4 test pack (examples/vcgflow/shaders): committed as .gxp files.
set(FPACK ${ROOT}/examples/vcgflow/shaders)
file(GLOB FPACK_SRC ${FPACK}/*.cg ${FPACK}/probes/*.cg)
foreach(src ${FPACK_SRC})
  get_filename_component(stem ${src} NAME_WE)
  get_filename_component(dir ${src} DIRECTORY)
  add_test(NAME flow_${stem} COMMAND vcg ${src} --check ${dir}/${stem}.gxp)
  add_test(NAME feval_${stem} COMMAND vcg ${src} --eval)
endforeach()

# The stage 3 bench (examples/bench/shaders): committed as .gxp files.
set(BPACK ${ROOT}/examples/bench/shaders)
file(GLOB BPACK_SRC ${BPACK}/*.cg)
foreach(src ${BPACK_SRC})
  get_filename_component(stem ${src} NAME_WE)
  add_test(NAME bench_${stem} COMMAND vcg ${src} --check ${BPACK}/${stem}.gxp)
  add_test(NAME beval_${stem} COMMAND vcg ${src} --eval)
endforeach()

# The library's own shaders (shaders/vgx2d_*.cg, vgx_splash_*.cg, vgx_clear_*.cg),
# committed as .gxp files and embedded in the library.
file(GLOB LIB2D_SRC ${ROOT}/shaders/vgx2d_*.cg ${ROOT}/shaders/vgx_splash_*.cg ${ROOT}/shaders/vgx_clear_*.cg)
foreach(src ${LIB2D_SRC})
  get_filename_component(stem ${src} NAME_WE)
  add_test(NAME lib_${stem} COMMAND vcg ${src} --check ${ROOT}/shaders/${stem}.gxp)
  add_test(NAME libeval_${stem} COMMAND vcg ${src} --eval)
endforeach()
