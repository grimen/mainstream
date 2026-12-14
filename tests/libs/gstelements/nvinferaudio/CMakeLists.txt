add_executable(test_nvinferaudio test_audio.c)
target_link_libraries(test_nvinferaudio PRIVATE gstelements_nvinferaudio)
add_test(NAME nvinferaudio_contract COMMAND test_nvinferaudio)

# Mel features, windowing and classifier meta against their published definitions.
add_executable(test_nvinferaudio_features test_audio_features.c)
target_link_libraries(test_nvinferaudio_features PRIVATE gstelements_nvinferaudio)
target_compile_options(test_nvinferaudio_features PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_nvinferaudio_features PRIVATE -Wl,--wrap=nvds_acquire_classifier_meta_from_pool
    -Wl,--wrap=nvds_acquire_label_info_meta_from_pool)
add_test(NAME nvinferaudio_features COMMAND test_nvinferaudio_features)
set_tests_properties(nvinferaudio_features PROPERTIES TIMEOUT 120)

# The element end to end on the CPU: stand-in MgxApi through mgx_set_api().
find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTCHECK_AUDIO REQUIRED IMPORTED_TARGET gstreamer-check-1.0)
add_executable(test_nvinferaudio_element test_audio_element.c ../nvinfer/nvinfer_mock_mgx.c)
target_include_directories(test_nvinferaudio_element PRIVATE ../nvinfer)
target_link_libraries(test_nvinferaudio_element PRIVATE gstelements_nvinferaudio
                                                        PkgConfig::GSTCHECK_AUDIO)
target_compile_options(test_nvinferaudio_element PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinferaudio_element
                           PRIVATE "NVINFERAUDIO_PLUGIN=\"$<TARGET_FILE:gstnvinferaudio>\"")
add_dependencies(test_nvinferaudio_element gstnvinferaudio)
set_target_properties(test_nvinferaudio_element PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvinferaudio_element COMMAND test_nvinferaudio_element)
set_tests_properties(nvinferaudio_element PROPERTIES TIMEOUT 120)

add_executable(test_nvinferaudio_ort_device test_audio_ort_device.c ../nvinfer/nvinfer_mock_mgx.c)
target_include_directories(test_nvinferaudio_ort_device
                           PRIVATE ../nvinfer ${CMAKE_SOURCE_DIR}/libs/gstelements/nvinferserver)
target_link_libraries(test_nvinferaudio_ort_device
                      PRIVATE gstelements_nvinferaudio PkgConfig::GSTCHECK_AUDIO ${CMAKE_DL_LIBS})
target_compile_options(test_nvinferaudio_ort_device PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_nvinferaudio_ort_device
    PRIVATE
    -Wl,--wrap=nvinferserver_ort_open
    -Wl,--wrap=nvinferserver_ort_run
    -Wl,--wrap=nvinferserver_ort_close
    -Wl,--wrap=provider_run
    -Wl,--wrap=dlopen
    -Wl,--wrap=dlsym)
set_target_properties(test_nvinferaudio_ort_device PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvinferaudio_ort_device COMMAND test_nvinferaudio_ort_device)
set_tests_properties(nvinferaudio_ort_device PROPERTIES TIMEOUT 120)
