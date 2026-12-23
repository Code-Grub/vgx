include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# Shader test pack: one app, title VGXT00001. The t_*.gxp shaders are built
# from shaders/t_*.gxasm (full-form text) and shaders/t_*.gxs (short form,
# written from scratch) by tools/gxptool (see shaders/assemble.sh); the
# others are vita2d's compiled shaders, used unchanged as controls.
set(VITA_APP_NAME "vgx shader tests")
set(VITA_TITLEID  "VGXT00001")
set(VITA_VERSION  "01.00")

set(SHADERTEST_SHADERS
  ${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders/color_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders/color_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders/color_swap_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/texture_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/texture_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/t_guid_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/t_fmul_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/t_mad_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/t_dot_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/t_comp_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/t_test_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/t_bits_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/t_half_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/t_smp_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/t_scratch_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/t_scratch14_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/t_scratch_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/t_kill_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/t_zw_src2_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/t_zw_comp_f.gxp
)

set(SHADERTEST_EMBEDDED)
foreach(gxp ${SHADERTEST_SHADERS})
  get_filename_component(stem ${gxp} NAME_WE)
  embed_binary(${gxp} ${stem}_gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
  list(APPEND SHADERTEST_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
endforeach()

add_executable(vgx_shadertest main.c ${SHADERTEST_EMBEDDED})
target_compile_options(vgx_shadertest PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_shadertest
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
)

vita_create_self(vgx_shadertest.self vgx_shadertest)
vita_create_vpk(vgx_shadertest.vpk ${VITA_TITLEID} vgx_shadertest.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
