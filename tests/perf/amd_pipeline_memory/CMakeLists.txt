# CPU unittest suite for the allocation-stack observer build and its report.
# Registered one test at a time through the ds_parity runner, which reports a
# skipped test (missing compiler) as skipped.
set(_amd_memory_runner ${CMAKE_CURRENT_SOURCE_DIR}/../ds_parity/ctest_runner.py)
file(GLOB _amd_memory_test_files CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/test_*.py)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_amd_memory_test_files})
execute_process(
    COMMAND python3 ${_amd_memory_runner} --dir ${CMAKE_CURRENT_SOURCE_DIR} --list
    OUTPUT_VARIABLE _amd_memory_test_ids
    RESULT_VARIABLE _amd_memory_list_result
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT _amd_memory_list_result EQUAL 0 OR _amd_memory_test_ids STREQUAL "")
    message(FATAL_ERROR "amd_pipeline_memory: cannot list the unittest suite")
endif()
string(REPLACE "\n" ";" _amd_memory_test_ids "${_amd_memory_test_ids}")
foreach(_amd_memory_test_id IN LISTS _amd_memory_test_ids)
    add_test(NAME amd_pipeline_memory.${_amd_memory_test_id}
        COMMAND python3 ${_amd_memory_runner} --dir ${CMAKE_CURRENT_SOURCE_DIR}
                ${_amd_memory_test_id})
    set_tests_properties(amd_pipeline_memory.${_amd_memory_test_id} PROPERTIES
        SKIP_RETURN_CODE 77 LABELS ds_parity)
endforeach()
