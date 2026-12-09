# CPU join tests always run. The AMD ctest is opt-in and has no
# skip path: ENSEMBLE_JOIN_COUNT_ENABLE_AMD registers it, and a missing runtime fails.
# HIP_VISIBLE_DEVICES=0 is set only on the deepstream-app child.
option(ENSEMBLE_JOIN_COUNT_ENABLE_AMD "Register AMD ensemble acceptance" OFF)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(ENSEMBLE_JOIN_COUNT_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)

add_executable(ensemble_join_count_join_fixture fixture.cpp
               "${ENSEMBLE_JOIN_COUNT_REPO}/src/libs/gstelements/nvinferserver/ensemble_join.cpp")
target_include_directories(ensemble_join_count_join_fixture PRIVATE
                           "${ENSEMBLE_JOIN_COUNT_REPO}/src/libs/gstelements/nvinferserver")
target_compile_features(ensemble_join_count_join_fixture PRIVATE cxx_std_17)
target_compile_options(ensemble_join_count_join_fixture PRIVATE -Wall -Wextra -Werror)

add_test(NAME ensemble_join_count_cpu COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                   "${CMAKE_CURRENT_LIST_DIR}" -p "test_*.py")
set_tests_properties(
    ensemble_join_count_cpu
    PROPERTIES TIMEOUT 60 WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
               ENVIRONMENT "ENSEMBLE_JOIN_COUNT_FIXTURE=$<TARGET_FILE:ensemble_join_count_join_fixture>")

if(ENSEMBLE_JOIN_COUNT_ENABLE_AMD)
    if(NOT TARGET deepstream-app OR NOT TARGET gstnvinferserver OR NOT TARGET triton_ensemble_triton_backend
       OR NOT TARGET triton_ensemble_processor OR NOT TARGET nvds_nvdcf)
        message(FATAL_ERROR
                "Ensemble join count needs deepstream-app, gstnvinferserver, triton_ensemble_triton_backend, triton_ensemble_processor, and nvds_nvdcf")
    endif()
    add_custom_target(
        ensemble_join_count_amd_plugins DEPENDS deepstream-app gstnvinferserver triton_ensemble_triton_backend
                                     triton_ensemble_processor nvds_nvdcf ensemble_join_count_join_fixture)
    add_test(
        NAME ensemble_join_count_amd
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py"
            "$<TARGET_FILE:deepstream-app>" "${CMAKE_BINARY_DIR}/gst-plugins"
            "$<TARGET_FILE:triton_ensemble_triton_backend>" "$<TARGET_FILE:triton_ensemble_processor>"
            "$<TARGET_FILE:nvds_nvdcf>" "${ENSEMBLE_JOIN_COUNT_REPO}" "${CMAKE_BINARY_DIR}/ensemble_join_count-mgx-cache")
    set_tests_properties(ensemble_join_count_amd PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE LABELS hardware
                                                  WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}")
endif()
