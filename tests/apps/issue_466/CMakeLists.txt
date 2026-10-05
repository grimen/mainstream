if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  cmake_minimum_required(VERSION 3.18)
  project(issue466_cpu_contract NONE)
  enable_testing()
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME issue466_capture_contract COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_LIST_DIR}" -p test_*.py)
add_test(NAME issue466_acceptance COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py")
set_tests_properties(issue466_acceptance PROPERTIES SKIP_RETURN_CODE 77)

option(ISSUE_466_ENABLE_AMD "Register Issue 466 AMD MaskTracker acceptance" OFF)
if(ISSUE_466_ENABLE_AMD)
  if(NOT TARGET deepstream-app OR NOT TARGET nvds_masktracker OR NOT TARGET nvdsgst_meta)
    message(FATAL_ERROR "ISSUE_466_ENABLE_AMD requires the mainstream src build")
  endif()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(ISSUE466_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
  get_filename_component(ISSUE466_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
  add_library(issue466_metadata_tap SHARED "${CMAKE_CURRENT_SOURCE_DIR}/metadata_tap.c")
  target_include_directories(issue466_metadata_tap PRIVATE "${ISSUE466_REPO_ROOT}/includes")
  target_link_libraries(issue466_metadata_tap PRIVATE PkgConfig::ISSUE466_GST nvdsgst_meta nvds_meta dl)
  target_compile_options(issue466_metadata_tap PRIVATE -Wall -Wextra -Werror)
  set_target_properties(issue466_metadata_tap PROPERTIES PREFIX "")
  add_test(NAME issue466_amd_acceptance
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/run_amd_acceptance.sh"
      "$<TARGET_FILE:deepstream-app>"
      "$<TARGET_FILE:issue466_metadata_tap>"
      "$<TARGET_FILE:nvds_masktracker>"
      "${CMAKE_BINARY_DIR}/gst-plugins")
  set_tests_properties(issue466_amd_acceptance PROPERTIES
    TIMEOUT 900
    RUN_SERIAL TRUE
    LABELS hardware
    ENVIRONMENT "ISSUE_466_ENABLE_AMD=1")
endif()
