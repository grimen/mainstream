# Unit tests of the provider/pipeline measurement harness: protocol plan, stage and
# capacity summaries, audit checks and the derived-summary generator. They need only
# a Python interpreter and git; no GPU, build product or evidence archive is read.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
foreach(_suite IN ITEMS final_protocol stage_summary capacity_summary audit_checks
                        summarize_final)
    add_test(NAME provider_pipeline_harness_${_suite}
             COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                     "${CMAKE_CURRENT_SOURCE_DIR}" -p test_${_suite}.py -v)
    set_tests_properties(provider_pipeline_harness_${_suite} PROPERTIES TIMEOUT 120)
endforeach()
