include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# vcg test pack: one app, title VGXV00001. Fragment shaders built from Cg
# by tools/vcg; the .gxp files are committed next to their .cg sources
# (tools/vcg's ctest checks that vcg still builds them byte for byte), so
# this build needs no host tools. shaders/run6/ holds run 6's shaders for
# the replay probe. Test 1 uses SDL's Sony-compiled texture_f
# (zlib) as a control.
set(VITA_APP_NAME "vgx vcg tests")
set(VITA_TITLEID  "VGXV00001")
set(VITA_VERSION  "01.00")

file(GLOB VCGTEST_SHADERS ${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.gxp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/run6/*.gxp)
list(APPEND VCGTEST_SHADERS ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gxptool/testdata/sdl/texture_f.gxp)

set(VCGTEST_EMBEDDED)
foreach(gxp ${VCGTEST_SHADERS})
  get_filename_component(stem ${gxp} NAME_WE)
  embed_binary(${gxp} ${stem}_gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
  list(APPEND VCGTEST_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
endforeach()

add_executable(vgx_vcgtest main.c ${VCGTEST_EMBEDDED})
target_compile_options(vgx_vcgtest PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_vcgtest
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
)

vita_create_self(vgx_vcgtest.self vgx_vcgtest)
vita_create_vpk(vgx_vcgtest.vpk ${VITA_TITLEID} vgx_vcgtest.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
