include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# vgx2d test pack: one app, title VGXD00001. Draws with the 2D API
# (vgx2d.h); test 16 also uses vita2d's compiled color shaders, unchanged.
set(VITA_APP_NAME "vgx 2D tests")
set(VITA_TITLEID  "VGXD00001")
set(VITA_VERSION  "01.00")

set(SPRITE2D_SHADERS
  ${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders/color_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders/color_f.gxp
)

set(SPRITE2D_EMBEDDED)
foreach(gxp ${SPRITE2D_SHADERS})
  get_filename_component(stem ${gxp} NAME_WE)
  embed_binary(${gxp} ${stem}_gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
  list(APPEND SPRITE2D_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
endforeach()

add_executable(vgx_sprite2d main.c ${SPRITE2D_EMBEDDED})
target_compile_options(vgx_sprite2d PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_sprite2d
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)

vita_create_self(vgx_sprite2d.self vgx_sprite2d)
vita_create_vpk(vgx_sprite2d.vpk ${VITA_TITLEID} vgx_sprite2d.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
