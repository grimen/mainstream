# Issue #472 AMD acceptance. CPU CI leaves this test unregistered.
# The runner sets HIP_VISIBLE_DEVICES=0 only on each audio-app child.
option(ISSUE_472_ENABLE_AMD "Register issue 472 AMD audio classification acceptance" OFF)
if(ISSUE_472_ENABLE_AMD)
    if(NOT TARGET gstnvinferaudio OR NOT TARGET gstnvmultistream OR NOT TARGET gstnvurisrcbin
       OR NOT TARGET pyds_shim)
        message(FATAL_ERROR
                "issue 472 needs gstnvinferaudio, gstnvmultistream, gstnvurisrcbin, and pyds_shim")
    endif()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    get_filename_component(ISSUE472_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    add_custom_target(issue_472_amd_plugins DEPENDS gstnvinferaudio gstnvmultistream gstnvurisrcbin
                                                    pyds_shim)
    add_test(
        NAME issue_472_amd
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
                "${CMAKE_BINARY_DIR}/gst-plugins" "${ISSUE472_REPO}")
    set_tests_properties(
        issue_472_amd PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE LABELS hardware
                                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
