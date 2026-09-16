# smoke test: proves the harness runs (A6 replaces with real suites)
add_test(NAME scaffold_smoke COMMAND ${CMAKE_COMMAND} -E echo "scaffold ok")
add_subdirectory(libs/nvds_meta)
add_subdirectory(libs/nvdsgst_meta)
add_subdirectory(libs/tracker/iou)
<<<<<<< HEAD
add_subdirectory(libs/infer/providers/migraphx)
=======
add_subdirectory(libs/gst_helper)
>>>>>>> eda9496 (nvdsgst_helper part 1: GstNvDsBufferPool + hidden-symbol helpers (packet A10))
