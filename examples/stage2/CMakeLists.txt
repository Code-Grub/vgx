include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# Stage 2 test pack: one app, title VGXS00001. Uses only the stage 2 API
# (no raw GXM calls) with vita2d's compiled shaders, unchanged.
set(VITA_APP_NAME "vgx stage 2 tests")
set(VITA_TITLEID  "VGXS00001")
set(VITA_VERSION  "01.00")

set(STAGE2_SHADERS
  ${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders/color_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders/color_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/../shadertest/shaders/texture_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gxptool/testdata/vita2d/texture_tint_f.gxp
)

set(STAGE2_EMBEDDED)
foreach(gxp ${STAGE2_SHADERS})
  get_filename_component(stem ${gxp} NAME_WE)
  embed_binary(${gxp} ${stem}_gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
  list(APPEND STAGE2_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
endforeach()

add_executable(vgx_stage2 main.c ${STAGE2_EMBEDDED})
target_compile_options(vgx_stage2 PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_stage2
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
)

vita_create_self(vgx_stage2.self vgx_stage2)
vita_create_vpk(vgx_stage2.vpk ${VITA_TITLEID} vgx_stage2.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
