get_filename_component(POSTPROCESS_FIXTURE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/fixtures" ABSOLUTE)

add_executable(test_nvdspostprocess test_nvdspostprocess.cpp)
target_link_libraries(test_nvdspostprocess PRIVATE gstelements_nvdspostprocess)
target_compile_options(
    test_nvdspostprocess PRIVATE -Wall -Wextra -Werror -Wno-missing-field-initializers
                                 -Wno-non-c-typedef-for-linkage)
target_compile_definitions(test_nvdspostprocess
                           PRIVATE "POSTPROCESS_FIXTURE_DIR=\"${POSTPROCESS_FIXTURE_DIR}\"")
set_target_properties(test_nvdspostprocess PROPERTIES LINKER_LANGUAGE CXX CXX_STANDARD 17)

add_test(NAME nvdspostprocess COMMAND test_nvdspostprocess)
set_tests_properties(nvdspostprocess PROPERTIES TIMEOUT 60)

add_executable(test_nvdspostprocess_faults test_nvdspostprocess_faults.cpp)
target_link_libraries(test_nvdspostprocess_faults PRIVATE gstelements_nvdspostprocess dl)
target_include_directories(test_nvdspostprocess_faults
                           PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer)
target_compile_options(
    test_nvdspostprocess_faults PRIVATE -Wall -Wextra -Werror -Wno-missing-field-initializers
                                        -Wno-non-c-typedef-for-linkage)
target_compile_definitions(
    test_nvdspostprocess_faults
    PRIVATE POSTPROCESS_PLUGIN_SO="${CMAKE_BINARY_DIR}/gst-plugins/gstnvdspostprocess.so")
target_link_options(
    test_nvdspostprocess_faults
    PRIVATE
    -Wl,--wrap=nvds_create_batch_meta
    -Wl,--wrap=nvds_acquire_obj_meta_from_pool
    -Wl,--wrap=nvds_acquire_classifier_meta_from_pool
    -Wl,--wrap=nvds_acquire_label_info_meta_from_pool
    -Wl,--wrap=nvds_acquire_user_meta_from_pool
    -Wl,--wrap=dlopen
    -Wl,--wrap=dlsym)
set_target_properties(test_nvdspostprocess_faults PROPERTIES LINKER_LANGUAGE CXX CXX_STANDARD 17)
add_dependencies(test_nvdspostprocess_faults gstnvdspostprocess)
add_test(NAME nvdspostprocess_faults COMMAND test_nvdspostprocess_faults)
set_tests_properties(nvdspostprocess_faults PROPERTIES TIMEOUT 60)
