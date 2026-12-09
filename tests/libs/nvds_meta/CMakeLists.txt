add_executable(test_nvds_meta test_nvds_meta.c)
target_include_directories(test_nvds_meta PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes)
target_link_libraries(test_nvds_meta PRIVATE nvds_meta)
target_compile_options(test_nvds_meta PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvds_meta COMMAND test_nvds_meta)

add_executable(test_audio_meta test_audio_meta.c)
target_link_libraries(test_audio_meta PRIVATE nvds_meta)
target_compile_options(test_audio_meta PRIVATE -Wall -Wextra -Werror -UNDEBUG)
add_test(NAME nvds_audio_meta_ownership COMMAND test_audio_meta)

# The audio mux copy path only needs the two metadata libraries, so its source
# is compiled into the test instead of linking the whole mux element library.
find_package(PkgConfig REQUIRED)
pkg_check_modules(MUX_AUDIO_META_TEST_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
set(MUX_AUDIO_META_SRC_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/libs/gstelements/mux)
add_executable(test_mux_audio_meta_copy test_mux_audio_meta_copy.c
               ${MUX_AUDIO_META_SRC_DIR}/mux_audio_meta.c)
target_include_directories(test_mux_audio_meta_copy PRIVATE ${MUX_AUDIO_META_SRC_DIR})
target_link_libraries(test_mux_audio_meta_copy PRIVATE nvdsgst_meta nvds_meta
                      PkgConfig::MUX_AUDIO_META_TEST_GST)
target_compile_options(test_mux_audio_meta_copy PRIVATE -Wall -Wextra -Werror)
add_test(NAME mux_audio_meta_copy COMMAND test_mux_audio_meta_copy)
