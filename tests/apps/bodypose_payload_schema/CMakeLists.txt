cmake_minimum_required(VERSION 3.20)
project(bodypose_payload_schema_payload LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(PAYLOAD REQUIRED IMPORTED_TARGET json-glib-1.0 uuid)

get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(PAYLOAD_CPP
    ${ROOT}/src/apps/reference_apps/deepstream-bodypose-3d/sources/deepstream-sdk/eventmsg_payload.cpp)

add_library(bodypose_payload_schema_payload SHARED ${PAYLOAD_CPP})
target_include_directories(bodypose_payload_schema_payload PRIVATE
    ${ROOT}/includes
    ${ROOT}/src/utils/nvmsgconv/deepstream_schema)
target_link_libraries(bodypose_payload_schema_payload PRIVATE PkgConfig::PAYLOAD)
target_link_options(bodypose_payload_schema_payload PRIVATE -Wl,--no-undefined)

add_executable(bodypose_payload_schema_driver driver.cpp)
target_include_directories(bodypose_payload_schema_driver PRIVATE
    ${ROOT}/includes
    ${ROOT}/src/utils/nvmsgconv/deepstream_schema)
target_link_libraries(bodypose_payload_schema_driver PRIVATE bodypose_payload_schema_payload PkgConfig::PAYLOAD)
target_compile_options(bodypose_payload_schema_driver PRIVATE -Wall -Wextra -Werror)

enable_testing()
add_test(NAME bodypose_payload_schema_link
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target bodypose_payload_schema_payload)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME bodypose_payload_schema_cpu_contract
    COMMAND ${Python3_EXECUTABLE} -m unittest discover
            -s ${CMAKE_CURRENT_SOURCE_DIR} -p test_payload.py -v)
set_tests_properties(bodypose_payload_schema_cpu_contract PROPERTIES ENVIRONMENT
    "BODYPOSE_PAYLOAD_SCHEMA_DRIVER=$<TARGET_FILE:bodypose_payload_schema_driver>;BODYPOSE_PAYLOAD_SCHEMA_LIB=$<TARGET_FILE:bodypose_payload_schema_payload>;BODYPOSE_PAYLOAD_SCHEMA_ROOT=${ROOT}")
