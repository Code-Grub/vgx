include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# Render to texture test pack: one app, title VGXR00001. Uses only the vgx
# API (no raw GXM calls) with vita2d's compiled shaders, unchanged.
set(VITA_APP_NAME "vgx render to texture tests")
set(VITA_TITLEID  "VGXR00001")
set(VITA_VERSION  "01.00")

set(RTT_SHADERS
  ${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders/color_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders/color_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/../shadertest/shaders/texture_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gxptool/testdata/vita2d/texture_tint_f.gxp
)

set(RTT_EMBEDDED)
foreach(gxp ${RTT_SHADERS})
  get_filename_component(stem ${gxp} NAME_WE)
  embed_binary(${gxp} ${stem}_gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
  list(APPEND RTT_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
endforeach()

add_executable(vgx_rtt main.c ${RTT_EMBEDDED})
target_compile_options(vgx_rtt PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_rtt
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
)

vita_create_self(vgx_rtt.self vgx_rtt)
vita_create_vpk(vgx_rtt.vpk ${VITA_TITLEID} vgx_rtt.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
