# CPU-only unittest suite for the parity harness's parsing, audit and gate
# logic. It needs no GPU, ROCm or Docker. Each test is registered on its own so
# that one skipped for a missing compiler or development header reports as
# skipped; the benchmarks themselves are acceptance evidence, not CTest cases.
file(GLOB _ds_parity_test_files CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/test_*.py)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             ${_ds_parity_test_files})
execute_process(
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/ctest_runner.py --list
    OUTPUT_VARIABLE _ds_parity_test_ids
    RESULT_VARIABLE _ds_parity_list_result
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT _ds_parity_list_result EQUAL 0 OR _ds_parity_test_ids STREQUAL "")
    message(FATAL_ERROR "ds_parity: cannot list the harness unittest suite")
endif()
string(REPLACE "\n" ";" _ds_parity_test_ids "${_ds_parity_test_ids}")
foreach(_ds_parity_test_id IN LISTS _ds_parity_test_ids)
    add_test(NAME ds_parity.${_ds_parity_test_id}
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/ctest_runner.py
                ${_ds_parity_test_id})
    set_tests_properties(ds_parity.${_ds_parity_test_id} PROPERTIES
        SKIP_RETURN_CODE 77
        LABELS ds_parity)
endforeach()
