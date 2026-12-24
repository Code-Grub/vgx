include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# vgx splash test app, title VGXL00001 (VGXS00001 is the stage 2 pack).
# Shows the optional start-up splash
# (vgx_splash.h). In a relay run it plays both styles, saves screenshots
# and checks the logo's colours on screen.
set(VITA_APP_NAME "vgx splash")
set(VITA_TITLEID  "VGXL00001")
set(VITA_VERSION  "01.00")

add_executable(vgx_splash main.c)
target_compile_options(vgx_splash PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_splash
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)

vita_create_self(vgx_splash.self vgx_splash)
vita_create_vpk(vgx_splash.vpk ${VITA_TITLEID} vgx_splash.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
