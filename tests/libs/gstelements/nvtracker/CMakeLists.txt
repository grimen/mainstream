find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTCHECK REQUIRED IMPORTED_TARGET gstreamer-check-1.0)
add_executable(test_nvtracker test_nvtracker.c)
target_link_libraries(test_nvtracker PRIVATE gstelements_nvtracker PkgConfig::GSTCHECK)
target_compile_options(test_nvtracker PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvtracker PRIVATE NVMOT_IOU_SO="$<TARGET_FILE:nvds_nvmot_iou>"
                             NVMOT_MASKTRACKER_SO="$<TARGET_FILE:nvds_masktracker>"
                             NVMOT_MASK_CONSUMER_SO="$<TARGET_FILE:nvmot_mask_consumer_mock>")
set_target_properties(test_nvtracker PROPERTIES LINKER_LANGUAGE CXX)
add_dependencies(test_nvtracker nvds_nvmot_iou nvds_masktracker)
add_test(NAME nvtracker COMMAND test_nvtracker)

add_library(nvmot_mask_consumer_mock MODULE nvmot_subbatch_mock.cpp)
target_include_directories(nvmot_mask_consumer_mock PRIVATE ${PROJECT_SOURCE_DIR}/../includes)
target_compile_definitions(nvmot_mask_consumer_mock PRIVATE NVMOT_MOCK_CONSUME_MASK=1)
set_target_properties(nvmot_mask_consumer_mock PROPERTIES PREFIX "" CXX_STANDARD 17)
add_dependencies(test_nvtracker nvmot_mask_consumer_mock)

add_library(nvmot_subbatch_mock MODULE nvmot_subbatch_mock.cpp)
target_include_directories(nvmot_subbatch_mock PRIVATE ${PROJECT_SOURCE_DIR}/../includes)
set_target_properties(nvmot_subbatch_mock PROPERTIES PREFIX "" CXX_STANDARD 17)
target_compile_definitions(test_nvtracker PRIVATE NVMOT_MOCK_SO="$<TARGET_FILE:nvmot_subbatch_mock>")
add_dependencies(test_nvtracker nvmot_subbatch_mock)

# Per-source EOS/pad deletion must leave the portable mux before aggregate EOS
# so a dynamic NvMOT context can be reused without disturbing its peer.
add_executable(test_nvtracker_mux test_nvtracker_mux.c)
target_link_libraries(test_nvtracker_mux PRIVATE gstelements_nvtracker gstelements_mux PkgConfig::GSTCHECK)
target_compile_options(test_nvtracker_mux PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvtracker_mux PRIVATE NVMOT_MOCK_SO="$<TARGET_FILE:nvmot_subbatch_mock>")
set_target_properties(test_nvtracker_mux PROPERTIES LINKER_LANGUAGE CXX)
add_dependencies(test_nvtracker_mux nvmot_subbatch_mock)
add_test(NAME nvtracker_mux COMMAND test_nvtracker_mux)
set_tests_properties(nvtracker_mux PROPERTIES TIMEOUT 30)

# Edge contracts: class-id lists, invalid sub-batches, NvMOT failures, world
# meta, frame-size precedence and the plugin entry points.
add_executable(test_nvtracker_edges test_nvtracker_edges.c)
target_link_libraries(test_nvtracker_edges PRIVATE gstelements_nvtracker gst_helper PkgConfig::GSTCHECK)
target_link_options(test_nvtracker_edges PRIVATE -Wl,--wrap=nvds_acquire_user_meta_from_pool)
target_compile_options(test_nvtracker_edges PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvtracker_edges PRIVATE
                           NVMOT_MOCK_SO="$<TARGET_FILE:nvmot_subbatch_mock>"
                           NVMOT_MASK_CONSUMER_SO="$<TARGET_FILE:nvmot_mask_consumer_mock>"
                           NVTRACKER_PLUGIN_SO="$<TARGET_FILE:gstnvtracker>")
set_target_properties(test_nvtracker_edges PROPERTIES LINKER_LANGUAGE CXX)
add_dependencies(test_nvtracker_edges nvmot_subbatch_mock nvmot_mask_consumer_mock gstnvtracker)
add_test(NAME nvtracker_edges COMMAND test_nvtracker_edges)
add_test(NAME nvtracker_plugin COMMAND test_nvtracker_edges plugin)
add_test(NAME nvtracker_plugin_register COMMAND test_nvtracker_edges plugin-register)
