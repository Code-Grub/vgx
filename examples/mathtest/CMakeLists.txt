include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# vgx maths test pack: one app, title VGXM00001. Checks and times the C
# and NEON versions of vgx_math (mathcheck.c, which also builds on a PC:
# see tests/host), then draws a cube field with vita2d's compiled color
# shaders (MIT, Sergi Granell), unchanged.
set(VITA_APP_NAME "vgx maths tests")
set(VITA_TITLEID  "VGXM00001")
set(VITA_VERSION  "01.00")

set(MATHTEST_SHADERS
  ${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders/color_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders/color_f.gxp
)

set(MATHTEST_EMBEDDED)
foreach(gxp ${MATHTEST_SHADERS})
  get_filename_component(stem ${gxp} NAME_WE)
  embed_binary(${gxp} ${stem}_gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
  list(APPEND MATHTEST_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
endforeach()

add_executable(vgx_mathtest main.c mathcheck.c ${MATHTEST_EMBEDDED})
# vgx_math_internal.h (both versions of each function) is in src/.
target_include_directories(vgx_mathtest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
target_compile_options(vgx_mathtest PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_mathtest
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)

vita_create_self(vgx_mathtest.self vgx_mathtest)
vita_create_vpk(vgx_mathtest.vpk ${VITA_TITLEID} vgx_mathtest.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
