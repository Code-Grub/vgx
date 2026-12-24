include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# The fragment shader, title ID and name can be swapped to build test variants
# that install next to the normal demo, for example the red/blue swap test:
#   -DCUBE_FRAGMENT_SHADER=<path>/shaders/color_swap_f.gxp
#   -DCUBE_TITLEID=VGXC00002 "-DCUBE_APP_NAME=vgx cube swap"
set(CUBE_FRAGMENT_SHADER ${CMAKE_CURRENT_SOURCE_DIR}/shaders/color_f.gxp CACHE FILEPATH "fragment shader for the cube")
set(CUBE_TITLEID "VGXC00001" CACHE STRING "title ID of the cube demo")
set(CUBE_APP_NAME "vgx cube" CACHE STRING "name shown on the LiveArea")

set(VITA_APP_NAME "${CUBE_APP_NAME}")
set(VITA_TITLEID  "${CUBE_TITLEID}")
set(VITA_VERSION  "01.00")

embed_binary(${CMAKE_CURRENT_SOURCE_DIR}/shaders/color_v.gxp color_v_gxp ${CMAKE_CURRENT_BINARY_DIR}/color_v_gxp.c)
embed_binary(${CUBE_FRAGMENT_SHADER} color_f_gxp ${CMAKE_CURRENT_BINARY_DIR}/color_f_gxp.c)

add_executable(vgx_cube
  main.c
  ${CMAKE_CURRENT_BINARY_DIR}/color_v_gxp.c
  ${CMAKE_CURRENT_BINARY_DIR}/color_f_gxp.c
)
target_compile_options(vgx_cube PRIVATE -O2 -Wall -std=gnu11)
target_compile_definitions(vgx_cube PRIVATE "CUBE_TITLEID=\"${CUBE_TITLEID}\"")
target_link_libraries(vgx_cube
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)
# Without it this build's code ends 1,720 bytes before a 64 KiB boundary,
# too close for vita-elf-create (see "If vita-elf-create fails" in the
# README); dropping unused code moves it clear.
target_link_options(vgx_cube PRIVATE -Wl,--gc-sections)

vita_create_self(eboot.bin vgx_cube)
vita_create_vpk(vgx_cube.vpk ${VITA_TITLEID} eboot.bin
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
