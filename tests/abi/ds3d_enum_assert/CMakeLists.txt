# Debug compile of the unmodified can sample, plus DataType widths.
find_package(PkgConfig REQUIRED)
pkg_check_modules(DS3D_ENUM_ASSERT_DEPS REQUIRED gstreamer-1.0 yaml-cpp)

get_filename_component(DS3D_ENUM_ASSERT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)

add_test(NAME ds3d_enum_assert_can_compile
         COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/compile_can.sh"
                 "${DS3D_ENUM_ASSERT_ROOT}"
                 "${CMAKE_CURRENT_SOURCE_DIR}/cuda-stub")
set_tests_properties(ds3d_enum_assert_can_compile PROPERTIES TIMEOUT 120)

add_executable(ds3d_enum_assert_datatype_bytes test_datatype_bytes.cpp)
target_include_directories(ds3d_enum_assert_datatype_bytes PRIVATE "${DS3D_ENUM_ASSERT_ROOT}/includes")
target_compile_features(ds3d_enum_assert_datatype_bytes PRIVATE cxx_std_14)
target_compile_options(ds3d_enum_assert_datatype_bytes PRIVATE -Wall -Wextra -Werror -UNDEBUG -O0)

add_executable(ds3d_enum_assert_datatype_bytes_ndebug test_datatype_bytes.cpp)
target_include_directories(ds3d_enum_assert_datatype_bytes_ndebug PRIVATE "${DS3D_ENUM_ASSERT_ROOT}/includes")
target_compile_features(ds3d_enum_assert_datatype_bytes_ndebug PRIVATE cxx_std_14)
target_compile_options(ds3d_enum_assert_datatype_bytes_ndebug PRIVATE -Wall -Wextra -Werror -O0)
target_compile_definitions(ds3d_enum_assert_datatype_bytes_ndebug PRIVATE NDEBUG)

add_test(NAME ds3d_enum_assert_datatype_bytes COMMAND ds3d_enum_assert_datatype_bytes sizes)
add_test(NAME ds3d_enum_assert_invalid_sentinel COMMAND ds3d_enum_assert_datatype_bytes sentinel)
add_test(NAME ds3d_enum_assert_invalid_aborts
         COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/expect_abort.sh"
                 "$<TARGET_FILE:ds3d_enum_assert_datatype_bytes>")
add_test(NAME ds3d_enum_assert_invalid_ndebug COMMAND ds3d_enum_assert_datatype_bytes_ndebug invalid)
add_test(NAME ds3d_enum_assert_sizes_ndebug COMMAND ds3d_enum_assert_datatype_bytes_ndebug sizes)
