cmake_minimum_required(VERSION 3.20)
project(issue_659_payload LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(PAYLOAD REQUIRED IMPORTED_TARGET json-glib-1.0 uuid)

get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(PAYLOAD_CPP
    ${ROOT}/src/apps/reference_apps/deepstream-bodypose-3d/sources/deepstream-sdk/eventmsg_payload.cpp)

add_library(issue_659_payload SHARED ${PAYLOAD_CPP})
target_include_directories(issue_659_payload PRIVATE
    ${ROOT}/includes
    ${ROOT}/src/utils/nvmsgconv/deepstream_schema)
target_link_libraries(issue_659_payload PRIVATE PkgConfig::PAYLOAD)
target_link_options(issue_659_payload PRIVATE -Wl,--no-undefined)

add_executable(issue_659_driver driver.cpp)
target_include_directories(issue_659_driver PRIVATE
    ${ROOT}/includes
    ${ROOT}/src/utils/nvmsgconv/deepstream_schema)
target_link_libraries(issue_659_driver PRIVATE issue_659_payload PkgConfig::PAYLOAD)
target_compile_options(issue_659_driver PRIVATE -Wall -Wextra -Werror)

enable_testing()
add_test(NAME issue_659_link
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target issue_659_payload)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME issue_659_cpu_contract
    COMMAND ${Python3_EXECUTABLE} -m unittest discover
            -s ${CMAKE_CURRENT_SOURCE_DIR} -p test_payload.py -v)
set_tests_properties(issue_659_cpu_contract PROPERTIES ENVIRONMENT
    "ISSUE_659_DRIVER=$<TARGET_FILE:issue_659_driver>;ISSUE_659_LIB=$<TARGET_FILE:issue_659_payload>;ISSUE_659_ROOT=${ROOT}")
