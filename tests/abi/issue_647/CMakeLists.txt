# #647: debug compile of the unmodified can sample, plus DataType widths.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ISSUE647_DEPS REQUIRED gstreamer-1.0 yaml-cpp)

get_filename_component(ISSUE647_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)

add_test(NAME issue_647_can_compile
         COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/compile_can.sh"
                 "${ISSUE647_ROOT}"
                 "${CMAKE_CURRENT_SOURCE_DIR}/cuda-stub")
set_tests_properties(issue_647_can_compile PROPERTIES TIMEOUT 120)

add_executable(issue647_datatype_bytes test_datatype_bytes.cpp)
target_include_directories(issue647_datatype_bytes PRIVATE "${ISSUE647_ROOT}/includes")
target_compile_features(issue647_datatype_bytes PRIVATE cxx_std_14)
target_compile_options(issue647_datatype_bytes PRIVATE -Wall -Wextra -Werror -UNDEBUG -O0)

add_executable(issue647_datatype_bytes_ndebug test_datatype_bytes.cpp)
target_include_directories(issue647_datatype_bytes_ndebug PRIVATE "${ISSUE647_ROOT}/includes")
target_compile_features(issue647_datatype_bytes_ndebug PRIVATE cxx_std_14)
target_compile_options(issue647_datatype_bytes_ndebug PRIVATE -Wall -Wextra -Werror -O0)
target_compile_definitions(issue647_datatype_bytes_ndebug PRIVATE NDEBUG)

add_test(NAME issue_647_datatype_bytes COMMAND issue647_datatype_bytes sizes)
add_test(NAME issue_647_invalid_sentinel COMMAND issue647_datatype_bytes sentinel)
add_test(NAME issue_647_invalid_aborts
         COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/expect_abort.sh"
                 "$<TARGET_FILE:issue647_datatype_bytes>")
add_test(NAME issue_647_invalid_ndebug COMMAND issue647_datatype_bytes_ndebug invalid)
add_test(NAME issue_647_sizes_ndebug COMMAND issue647_datatype_bytes_ndebug sizes)
