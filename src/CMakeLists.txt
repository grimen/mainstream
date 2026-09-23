# mainstream Tier-1 scaffold (A0) — packet owners replace stubs; build system owned by A0/A8
cmake_minimum_required(VERSION 3.16)
project(mainstream_libs C CXX)
# GCC < 15 defaults to C17: frozen includes/nvdsmeta_schema.h uses bool without <stdbool.h>.
add_compile_options($<$<COMPILE_LANGUAGE:C>:-include$<SEMICOLON>stdbool.h>)
enable_testing()
add_subdirectory(utils/nvll_osd_hip)
add_subdirectory(libs)
add_subdirectory(bindings/pyds_lite)
add_subdirectory(bindings/pynvvideocodec)
add_subdirectory(bindings/nvimgcodec)
add_subdirectory(bindings/pyservicemaker)
add_subdirectory(bindings/cvcuda)
add_subdirectory(apps/mainstream-app)
add_subdirectory(../tests tests)  # tests/ at repo root
