if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  cmake_minimum_required(VERSION 3.20)
  project(issue_467_contract LANGUAGES NONE)
  include(CTest)
  enable_testing()
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(REPOSITORY_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../..")
set(FIXTURE_ROOT "${REPOSITORY_ROOT}/tests/fixtures/issue_467")

add_custom_target(issue_467_contract_files ALL
  COMMAND "${CMAKE_COMMAND}" -E echo "issue 467 CPU contract files ready")

add_test(NAME issue_467_source_contract
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/source_contract.py"
          --repository "${REPOSITORY_ROOT}")

add_test(NAME issue_467_unmodified_amd_blockers
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/blocker_contract.py"
          --repository "${REPOSITORY_ROOT}")

add_test(NAME issue_467_provenance_mutations
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/provenance_contract_test.py"
          --output-dir "${CMAKE_CURRENT_BINARY_DIR}/provenance-mutations")

foreach(_case IN ITEMS accept reject-2d reject-ephemeral reject-nonfinite)
  add_test(NAME "issue_467_oracle_${_case}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/oracle_contract_test.py"
            --repository "${REPOSITORY_ROOT}"
            --case "${_case}")
endforeach()

add_test(NAME issue_467_cmake_subdirectory_contract
  COMMAND "${CMAKE_COMMAND}"
          -S "${CMAKE_CURRENT_LIST_DIR}/integration-parent"
          -B "${CMAKE_CURRENT_BINARY_DIR}/integration-parent-build"
          -G Ninja)

add_test(NAME issue_467_hardware_acceptance
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/acceptance.py"
          --repository "${REPOSITORY_ROOT}")
set_tests_properties(issue_467_hardware_acceptance PROPERTIES
  SKIP_RETURN_CODE 77
  TIMEOUT 15)

add_test(NAME issue_467_hardware_opt_in_fails_closed
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/acceptance.py"
          --repository "${REPOSITORY_ROOT}")
set_tests_properties(issue_467_hardware_opt_in_fails_closed PROPERTIES
  ENVIRONMENT "ISSUE_467_ENABLE_HARDWARE=1"
  WILL_FAIL TRUE
  TIMEOUT 15)

add_test(NAME issue_467_hand_authored_evidence_rejected
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/hardware_blocker_test.py"
          --repository "${REPOSITORY_ROOT}"
          --output-dir "${CMAKE_CURRENT_BINARY_DIR}/hand-authored")

option(ISSUE_467_ENABLE_AMD "Register Issue 467 AMD tracker-3d acceptance" OFF)
if(ISSUE_467_ENABLE_AMD)
  if(NOT TARGET deepstream-app OR NOT TARGET nvds_nvdcf)
    message(FATAL_ERROR "ISSUE_467_ENABLE_AMD requires the mainstream src build")
  endif()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(ISSUE467_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
  add_library(issue467_metadata_tap SHARED "${CMAKE_CURRENT_SOURCE_DIR}/metadata_tap.c")
  target_link_libraries(issue467_metadata_tap PRIVATE PkgConfig::ISSUE467_GST dl)
  target_compile_options(issue467_metadata_tap PRIVATE -Wall -Wextra -Werror)
  set_target_properties(issue467_metadata_tap PROPERTIES PREFIX "")
  add_test(NAME issue_467_amd_acceptance
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/run_amd_acceptance.sh"
      "$<TARGET_FILE:deepstream-app>"
      "$<TARGET_FILE:issue467_metadata_tap>"
      "$<TARGET_FILE:nvds_nvdcf>"
      "${CMAKE_BINARY_DIR}/gst-plugins")
  set_tests_properties(issue_467_amd_acceptance PROPERTIES
    TIMEOUT 1800
    RUN_SERIAL TRUE
    LABELS hardware
    ENVIRONMENT "ISSUE_467_ENABLE_AMD=1")
endif()
