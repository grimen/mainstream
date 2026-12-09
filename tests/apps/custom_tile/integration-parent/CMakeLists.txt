cmake_minimum_required(VERSION 3.20)
project(custom_tile_parent LANGUAGES C)
include(CTest)

set(_custom_tile_parent_project "${PROJECT_NAME}")
add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/.." custom-tile-suite)
if(NOT "${PROJECT_NAME}" STREQUAL "${_custom_tile_parent_project}")
  message(FATAL_ERROR "Custom tile subdirectory reset the parent project")
endif()
