if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.18)
    project(masktracker_cpu_contract NONE)
    enable_testing()
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME masktracker_capture_contract COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                                "${CMAKE_CURRENT_LIST_DIR}" -p test_*.py)
option(MASKTRACKER_ENABLE_AMD "Register AMD MaskTracker acceptance" OFF)
# run_acceptance.py alone always skips: only run_amd_acceptance.sh supplies its
# inputs. With the option ON, masktracker_amd_acceptance runs it instead.
if(NOT MASKTRACKER_ENABLE_AMD)
    add_test(NAME masktracker_acceptance COMMAND "${Python3_EXECUTABLE}"
                                              "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py")
    set_tests_properties(masktracker_acceptance PROPERTIES SKIP_RETURN_CODE 77)
endif()
if(MASKTRACKER_ENABLE_AMD)
    if(NOT TARGET deepstream-app OR NOT TARGET nvds_masktracker)
        message(FATAL_ERROR "MASKTRACKER_ENABLE_AMD requires the mainstream src build")
    endif()
    add_test(
        NAME masktracker_amd_acceptance
        COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/run_amd_acceptance.sh" "$<TARGET_FILE:deepstream-app>"
                "$<TARGET_FILE:nvds_masktracker>" "${CMAKE_BINARY_DIR}/gst-plugins")
    set_tests_properties(
        masktracker_amd_acceptance
        PROPERTIES TIMEOUT
                   900
                   RUN_SERIAL
                   TRUE
                   LABELS
                   hardware
                   ENVIRONMENT
                   "MASKTRACKER_ENABLE_AMD=1")
endif()
