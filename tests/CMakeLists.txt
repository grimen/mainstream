# smoke test: proves the harness runs (A6 replaces with real suites)
add_test(NAME scaffold_smoke COMMAND ${CMAKE_COMMAND} -E echo "scaffold ok")
add_subdirectory(libs/nvds_meta)
add_subdirectory(libs/nvdsgst_meta)
