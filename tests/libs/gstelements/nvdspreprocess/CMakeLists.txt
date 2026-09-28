get_filename_component(PREPROCESS_FIXTURE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/fixtures" ABSOLUTE)

add_executable(test_nvdspreprocess test_nvdspreprocess.cpp)
target_link_libraries(test_nvdspreprocess PRIVATE gstelements_nvdspreprocess)
target_compile_options(test_nvdspreprocess PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvdspreprocess PRIVATE
                           "PREPROCESS_FIXTURE_DIR=\"${PREPROCESS_FIXTURE_DIR}\""
                           "MUX_PLUGIN_PATH=\"$<TARGET_FILE:gstnvmultistream>\"")
add_dependencies(test_nvdspreprocess gstnvmultistream)
set_target_properties(test_nvdspreprocess PROPERTIES LINKER_LANGUAGE CXX CXX_STANDARD 17)

add_test(NAME nvdspreprocess COMMAND test_nvdspreprocess)
set_tests_properties(nvdspreprocess PROPERTIES TIMEOUT 60)

add_test(NAME nvdspreprocess_gpu COMMAND test_nvdspreprocess gpu)
set_tests_properties(nvdspreprocess_gpu PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")

if(NOT CMAKE_HIP_ARCHITECTURES)
    set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
endif()
if(TARGET gstelements_nvdspreprocess_hip)
    set_target_properties(test_nvdspreprocess PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
