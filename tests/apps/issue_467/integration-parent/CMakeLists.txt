cmake_minimum_required(VERSION 3.20)
project(issue_467_parent LANGUAGES NONE)
include(CTest)

set(_issue_467_parent_project "${PROJECT_NAME}")
add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/.." issue-467-suite)
if(NOT "${PROJECT_NAME}" STREQUAL "${_issue_467_parent_project}")
  message(FATAL_ERROR "issue 467 subdirectory reset the parent project")
endif()
