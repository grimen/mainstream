cmake_minimum_required(VERSION 3.20)
project(issue_461_parent LANGUAGES C)
include(CTest)

set(_issue_461_parent_project "${PROJECT_NAME}")
add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/.." issue-461-suite)
if(NOT "${PROJECT_NAME}" STREQUAL "${_issue_461_parent_project}")
  message(FATAL_ERROR "issue 461 subdirectory reset the parent project")
endif()
