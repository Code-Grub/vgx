include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# vcg vertex test pack: one app, title VGXW00001. Vertex and fragment
# shaders built from Cg by tools/vcg; the .gxp files are committed next to
# their sources (tools/vcg's ctest checks that vcg still builds them byte
# for byte), so this build needs no host tools. The rebuilt test-set
# shaders' sources are in tools/vcg/tests/vtargets. Test 1 uses
# ClassiCube's Sony-compiled textured_v (BSD) as a control.
# shaders/run10/ holds probes for hardware run 10 (run 10's MATH shader
# byte for byte, and two short-form shaders built with gxptool asm);
# shaders/run11/ holds three more short-form probes for i3.
set(VITA_APP_NAME "vgx vcg vertex tests")
set(VITA_TITLEID  "VGXW00001")
set(VITA_VERSION  "01.00")

file(GLOB VCGVERT_SHADERS ${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.gxp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/run10/*.gxp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/run11/*.gxp)
list(APPEND VCGVERT_SHADERS ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gxptool/testdata/classicube/textured_v.gxp)

set(VCGVERT_EMBEDDED)
foreach(gxp ${VCGVERT_SHADERS})
  get_filename_component(stem ${gxp} NAME_WE)
  embed_binary(${gxp} ${stem}_gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
  list(APPEND VCGVERT_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
endforeach()

add_executable(vgx_vcgvert main.c ${VCGVERT_EMBEDDED})
target_compile_options(vgx_vcgvert PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_vcgvert
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
)

vita_create_self(vgx_vcgvert.self vgx_vcgvert)
vita_create_vpk(vgx_vcgvert.vpk ${VITA_TITLEID} vgx_vcgvert.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
