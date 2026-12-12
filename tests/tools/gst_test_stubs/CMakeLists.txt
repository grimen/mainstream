# Test-only GStreamer stub plugins (registered with mainstream_gst_test_stub)
# must stay out of every other test's registry.
get_property(_gst_stubs GLOBAL PROPERTY MAINSTREAM_GST_TEST_STUBS)
set(_gst_stub_files "")
foreach(_stub IN LISTS _gst_stubs)
    if(TARGET ${_stub})
        list(APPEND _gst_stub_files "$<TARGET_FILE:${_stub}>")
    endif()
endforeach()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME gst_test_stub_isolation
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_isolation.py" --build-dir
                 "${CMAKE_BINARY_DIR}" --ctest "${CMAKE_CTEST_COMMAND}" ${_gst_stub_files})
set_tests_properties(gst_test_stub_isolation PROPERTIES TIMEOUT 600 SKIP_RETURN_CODE 77)
