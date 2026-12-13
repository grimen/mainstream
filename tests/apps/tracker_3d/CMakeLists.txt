if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  cmake_minimum_required(VERSION 3.20)
  project(tracker_3d_contract LANGUAGES NONE)
  include(CTest)
  enable_testing()
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(REPOSITORY_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../..")
set(FIXTURE_ROOT "${REPOSITORY_ROOT}/tests/fixtures/tracker_3d")

add_custom_target(tracker_3d_contract_files ALL
  COMMAND "${CMAKE_COMMAND}" -E echo "Tracker 3D CPU contract files ready")

add_test(NAME tracker_3d_source_contract
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/source_contract.py"
          --repository "${REPOSITORY_ROOT}")

add_test(NAME tracker_3d_unmodified_amd_blockers
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/blocker_contract.py"
          --repository "${REPOSITORY_ROOT}")

add_test(NAME tracker_3d_provenance_mutations
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/provenance_contract_test.py"
          --output-dir "${CMAKE_CURRENT_BINARY_DIR}/provenance-mutations")

foreach(_case IN ITEMS accept reject-2d reject-ephemeral reject-nonfinite)
  add_test(NAME "tracker_3d_oracle_${_case}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/oracle_contract_test.py"
            --repository "${REPOSITORY_ROOT}"
            --case "${_case}")
endforeach()

add_test(NAME tracker_3d_cmake_subdirectory_contract
  COMMAND "${CMAKE_COMMAND}"
          -S "${CMAKE_CURRENT_LIST_DIR}/integration-parent"
          -B "${CMAKE_CURRENT_BINARY_DIR}/integration-parent-build"
          -G Ninja)

option(TRACKER_3D_ENABLE_AMD "Register AMD tracker-3d acceptance" OFF)
# Without captured evidence this verifier always skips. With the option ON,
# tracker_3d_amd_acceptance runs the app, so the placeholder is not registered.
if(NOT TRACKER_3D_ENABLE_AMD)
  add_test(NAME tracker_3d_hardware_acceptance
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/acceptance.py"
            --repository "${REPOSITORY_ROOT}")
  set_tests_properties(tracker_3d_hardware_acceptance PROPERTIES
    SKIP_RETURN_CODE 77
    TIMEOUT 15)
endif()

add_test(NAME tracker_3d_hardware_opt_in_fails_closed
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/acceptance.py"
          --repository "${REPOSITORY_ROOT}")
set_tests_properties(tracker_3d_hardware_opt_in_fails_closed PROPERTIES
  ENVIRONMENT "TRACKER_3D_ENABLE_HARDWARE=1"
  WILL_FAIL TRUE
  TIMEOUT 15)

add_test(NAME tracker_3d_hand_authored_evidence_rejected
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/hardware_blocker_test.py"
          --repository "${REPOSITORY_ROOT}"
          --output-dir "${CMAKE_CURRENT_BINARY_DIR}/hand-authored")

if(TRACKER_3D_ENABLE_AMD)
  if(NOT TARGET deepstream-app OR NOT TARGET nvds_nvdcf)
    message(FATAL_ERROR "TRACKER_3D_ENABLE_AMD requires the mainstream src build")
  endif()
  add_test(NAME tracker_3d_amd_acceptance
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/run_amd_acceptance.sh"
      "$<TARGET_FILE:deepstream-app>"
      "$<TARGET_FILE:nvds_nvdcf>"
      "${CMAKE_BINARY_DIR}/gst-plugins")
  set_tests_properties(tracker_3d_amd_acceptance PROPERTIES
    TIMEOUT 1800
    RUN_SERIAL TRUE
    LABELS hardware
    ENVIRONMENT "TRACKER_3D_ENABLE_AMD=1")
endif()
