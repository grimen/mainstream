cmake_minimum_required(VERSION 3.20)
project(tracker_3d_parent LANGUAGES NONE)
include(CTest)

set(_tracker_3d_parent_project "${PROJECT_NAME}")
add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/.." tracker-3d-suite)
if(NOT "${PROJECT_NAME}" STREQUAL "${_tracker_3d_parent_project}")
  message(FATAL_ERROR "Tracker 3D subdirectory reset the parent project")
endif()
