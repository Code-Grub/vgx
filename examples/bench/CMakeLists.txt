include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# Stage 3 bench: the same scenes drawn through vgx (VGXB00001) and through
# vitaGL (VGXB00002), with the same frame-time logging. Shaders are built
# from Cg by tools/vcg and committed next to their sources, so the Vita
# build needs no host tools. The vitaGL build is made only when VitaSDK's
# vitaGL package is installed (vdpm vitaGL); it is a comparison tool and
# links LGPL code, so it is never shipped with vgx.

set(BENCH_SHADERS sprite_v sprite_f mesh_v)
set(BENCH_EMBEDDED)
foreach(stem ${BENCH_SHADERS})
  embed_binary(${CMAKE_CURRENT_SOURCE_DIR}/shaders/${stem}.gxp ${stem}_gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
  list(APPEND BENCH_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
endforeach()

# --- vgx build ---
add_executable(vgx_bench bench.c backend_vgx.c ${BENCH_EMBEDDED})
target_compile_options(vgx_bench PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_bench vgx SceGxm_stub SceDisplay_stub SceCtrl_stub m)
vita_create_self(vgx_bench.self vgx_bench)
vita_create_vpk(vgx_bench.vpk VGXB00001 vgx_bench.self
  VERSION "01.00"
  NAME "vgx bench (vgx)"
  FILE sce_sys/icon0.png sce_sys/icon0.png
)

# --- vitaGL build (its own directory: vita_create_vpk keeps per-directory
# state, so two vpks in one directory clash) ---
find_library(BENCH_VITAGL_LIB vitaGL)
if(BENCH_VITAGL_LIB)
  add_subdirectory(vitagl)
else()
  message(STATUS "vitaGL not found: skipping the vitaGL bench build")
endif()
