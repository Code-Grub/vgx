include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# vcg milestone 4 test pack: one app, title VGXF00001. Fragment shaders
# built from Cg by tools/vcg; the .gxp files are committed next to their
# .cg sources (tools/vcg's ctest checks that vcg still builds them byte for
# byte), so this build needs no host tools. Two Sony-compiled controls:
# SDL's texture_f (zlib) and ClassiCube's textured_alpha_none_f
# (BSD 3-clause), both from tools/gxptool/testdata.
set(VITA_APP_NAME "vgx vcg M4 tests")
set(VITA_TITLEID  "VGXF00001")
set(VITA_VERSION  "01.00")

file(GLOB VCGFLOW_SHADERS ${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.gxp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/probes/*.gxp)
list(APPEND VCGFLOW_SHADERS
  ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gxptool/testdata/sdl/texture_f.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gxptool/testdata/classicube/textured_alpha_none_f.gxp)

set(VCGFLOW_EMBEDDED)
foreach(gxp ${VCGFLOW_SHADERS})
  get_filename_component(stem ${gxp} NAME_WE)
  embed_binary(${gxp} ${stem}_gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
  list(APPEND VCGFLOW_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
endforeach()

add_executable(vgx_vcgflow main.c ${VCGFLOW_EMBEDDED})
target_compile_options(vgx_vcgflow PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_vcgflow
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)

vita_create_self(vgx_vcgflow.self vgx_vcgflow)
vita_create_vpk(vgx_vcgflow.vpk ${VITA_TITLEID} vgx_vcgflow.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
