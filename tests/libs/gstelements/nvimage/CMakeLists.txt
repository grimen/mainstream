add_executable(test_nvjpeg test_nvjpeg.c)
target_link_libraries(test_nvjpeg PRIVATE gstelements_nvimage)
target_compile_options(test_nvjpeg PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvjpeg COMMAND test_nvjpeg)
set_tests_properties(nvjpeg PROPERTIES ENVIRONMENT "G_DEBUG=fatal-criticals")

add_executable(test_nvimage test_nvimage.c)
target_link_libraries(test_nvimage PRIVATE gstelements_nvimage)
target_compile_options(test_nvimage PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvimage COMMAND test_nvimage)

add_executable(test_nvjpeg_va test_nvjpeg_va.c)
target_link_libraries(test_nvjpeg_va PRIVATE gstelements_nvimage)
target_compile_options(test_nvjpeg_va PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvjpeg_va COMMAND test_nvjpeg_va)
set_tests_properties(nvjpeg_va PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvimage_faults test_nvimage_faults.c)
target_link_libraries(test_nvimage_faults PRIVATE gstelements_nvimage ${CMAKE_DL_LIBS})
target_compile_definitions(test_nvimage_faults PRIVATE PLUGIN_SO="$<TARGET_FILE:gstnvimage>")
target_compile_options(test_nvimage_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_nvimage_faults
    PRIVATE
    -Wl,--wrap=gst_element_factory_find
    -Wl,--wrap=gst_element_factory_make
    -Wl,--wrap=gst_nv_image_ghost_link
    -Wl,--wrap=gst_element_set_state
    -Wl,--wrap=gst_element_get_state
    -Wl,--wrap=gst_event_parse_caps)
add_dependencies(test_nvimage_faults gstnvimage)
add_test(NAME nvimage_faults COMMAND test_nvimage_faults)
set_tests_properties(nvimage_faults PROPERTIES TIMEOUT 60)
