# vitaGL build of the bench (VGXB00002). See ../CMakeLists.txt.
set(B ${CMAKE_CURRENT_SOURCE_DIR}/..)
add_executable(vgl_bench ${B}/bench.c ${B}/backend_vgl.c
  ${B}/../../src/vgx_test.c ${BENCH_EMBEDDED})
target_include_directories(vgl_bench PRIVATE ${B} ${B}/../../include ${B}/../../src)
target_compile_options(vgl_bench PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgl_bench
  vitaGL vitashark SceShaccCgExt mathneon taihen_stub
  SceShaccCg_stub SceKernelDmacMgr_stub SceGxm_stub SceDisplay_stub SceCtrl_stub
  SceAppMgr_stub SceCommonDialog_stub SceSysmodule_stub SceIofilemgr_stub
  SceAppUtil_stub stdc++ pthread m
)
vita_create_self(vgl_bench.self vgl_bench)
# vita_create_vpk is a macro whose flags leak in from the parent directory.
set(VITA_PACK_VPK_FLAGS "")
set(VITA_MKSFOEX_FLAGS "")
vita_create_vpk(vgl_bench.vpk VGXB00002 vgl_bench.self
  VERSION "01.00"
  NAME "vgx bench (vitaGL)"
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
