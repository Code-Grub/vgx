include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# Batching, uniform skip and profiler test pack, title VGXP00001, in two
# builds of the same source: vgx_perftest (plain vgx, the timing run; the
# vpk to install) and vgx_perftest_prof (vgx_prof, counts and overlay; its
# eboot replaces the first for its own relay job). Uses the bench's shaders.
set(VITA_APP_NAME "vgx perf feature tests")
set(VITA_TITLEID  "VGXP00001")
set(VITA_VERSION  "01.00")

set(PERFTEST_EMBEDDED)
foreach(stem sprite_v sprite_f mesh_v)
  embed_binary(${CMAKE_CURRENT_SOURCE_DIR}/../bench/shaders/${stem}.gxp ${stem}_gxp
    ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
  list(APPEND PERFTEST_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
endforeach()

add_executable(vgx_perftest main.c ${PERFTEST_EMBEDDED})
target_compile_options(vgx_perftest PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_perftest
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)

add_executable(vgx_perftest_prof main.c ${PERFTEST_EMBEDDED})
target_compile_options(vgx_perftest_prof PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_perftest_prof
  vgx_prof
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)
vita_create_self(vgx_perftest_prof.self vgx_perftest_prof)

vita_create_self(vgx_perftest.self vgx_perftest)
vita_create_vpk(vgx_perftest.vpk ${VITA_TITLEID} vgx_perftest.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
