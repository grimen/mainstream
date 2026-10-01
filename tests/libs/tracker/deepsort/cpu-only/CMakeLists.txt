cmake_minimum_required(VERSION 3.28)
project(deepsort_host_only C CXX)
enable_testing()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)
# Compile the real provider to satisfy production linking, but deny its use in
# the CPU tracker fixture. Neither subdirectory performs hardware discovery.
add_subdirectory(${REPO_ROOT}/src/libs/infer/providers/migraphx provider_compile_only)
add_subdirectory(${REPO_ROOT}/src/libs/tracker/deepsort deepsort)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/.. tests)
target_sources(test_deepsort PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/deny_provider.cpp)
target_link_options(test_deepsort PRIVATE -Wl,--wrap=provider_create)
set_property(TEST nvmot_deepsort DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/..
             PROPERTY ENVIRONMENT "MAINSTREAM_TEST_REID_MIGRAPHX=0")
