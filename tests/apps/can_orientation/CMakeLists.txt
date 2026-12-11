# Can-orientation local targets; A0 registers this directory in tests/CMakeLists.txt.
find_package(PkgConfig REQUIRED)
pkg_check_modules(CAN_ORIENTATION_DEPS REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0 gstreamer-base-1.0 yaml-cpp)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(CAN_ORIENTATION_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(CAN_ORIENTATION_APP_DIR "${CAN_ORIENTATION_ROOT}/src/apps/sample_apps/deepstream-can-orientation-app")
set_source_files_properties("${CAN_ORIENTATION_APP_DIR}/deepstream_can_main.cpp"
                            "${CAN_ORIENTATION_APP_DIR}/deepstream_can_context.cpp"
                            PROPERTIES COMPILE_OPTIONS "-w")
add_library(can_orientation_can_axis_customlib MODULE can_axis_customlib.c axis_math.c)
target_include_directories(can_orientation_can_axis_customlib PRIVATE
                           "${CAN_ORIENTATION_ROOT}/includes"
                           "${CAN_ORIENTATION_ROOT}/src/libs/gstelements/videotemplate")
target_link_libraries(can_orientation_can_axis_customlib PRIVATE PkgConfig::CAN_ORIENTATION_DEPS
                      nvdsgst_meta nvds_meta m)
if(TARGET nvbufsurface)
    target_link_libraries(can_orientation_can_axis_customlib PRIVATE nvbufsurface)
endif()
target_compile_options(can_orientation_can_axis_customlib PRIVATE -Wall -Wextra -Werror)
set_target_properties(can_orientation_can_axis_customlib PROPERTIES PREFIX ""
                      OUTPUT_NAME "can_orientation_can_axis_customlib")

add_executable(can_orientation_sample "${CAN_ORIENTATION_APP_DIR}/deepstream_can_main.cpp"
               "${CAN_ORIENTATION_APP_DIR}/deepstream_can_context.cpp" observe.cpp)
target_include_directories(can_orientation_sample PRIVATE "${CAN_ORIENTATION_ROOT}/includes"
                           "${CAN_ORIENTATION_ROOT}/src/libs")
target_link_libraries(can_orientation_sample PRIVATE PkgConfig::CAN_ORIENTATION_DEPS nvdsgst_meta nvds_meta
                      m ${CMAKE_DL_LIBS} pthread)
target_compile_features(can_orientation_sample PRIVATE cxx_std_17)
target_link_options(can_orientation_sample PRIVATE -Wl,--wrap=gst_pad_add_probe)

# Off in the CPU gate so a missing opt-in cannot SKIP-succeed. The host AMD
# configure turns it on and links a real HIP device query instead of the abort stub.
option(CAN_ORIENTATION_ENABLE_AMD "Register AMD device acceptance" OFF)
if(CAN_ORIENTATION_ENABLE_AMD)
    target_compile_definitions(can_orientation_can_axis_customlib PRIVATE CAN_ORIENTATION_HAVE_HIP=1)
    target_include_directories(can_orientation_can_axis_customlib PRIVATE /opt/rocm/include)
    target_link_libraries(can_orientation_can_axis_customlib PRIVATE /opt/rocm/lib/libamdhip64.so)
    add_library(can_orientation_cuda_hip_guard OBJECT cuda_hip_guard.cpp)
    target_include_directories(can_orientation_cuda_hip_guard PRIVATE /opt/rocm/include)
    target_compile_definitions(can_orientation_cuda_hip_guard PRIVATE __HIP_PLATFORM_AMD__=1)
    target_compile_features(can_orientation_cuda_hip_guard PRIVATE cxx_std_17)
    target_sources(can_orientation_sample PRIVATE $<TARGET_OBJECTS:can_orientation_cuda_hip_guard>)
    target_include_directories(can_orientation_sample BEFORE PRIVATE
                               "${CMAKE_CURRENT_SOURCE_DIR}/cuda-stub")
    target_link_libraries(can_orientation_sample PRIVATE /opt/rocm/lib/libamdhip64.so)
    set_target_properties(can_orientation_sample PROPERTIES OUTPUT_NAME deepstream-can-orientation-app)
else()
    target_sources(can_orientation_sample PRIVATE cuda_compile_stub.cpp)
    target_compile_definitions(can_orientation_sample PRIVATE NDEBUG)
    target_include_directories(can_orientation_sample PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/cuda-stub")
    set_target_properties(can_orientation_sample PROPERTIES OUTPUT_NAME deepstream-can-orientation-app-cpu-stub)
endif()

add_executable(can_orientation_test_axis test_axis.c axis_math.c)
target_link_libraries(can_orientation_test_axis PRIVATE m)
target_compile_options(can_orientation_test_axis PRIVATE -Wall -Wextra -Werror)
add_test(NAME can_orientation_axis_contract COMMAND can_orientation_test_axis
         "${CAN_ORIENTATION_ROOT}/tests/fixtures/can_orientation/can_axes.grey")
add_test(NAME can_orientation_capture_contract COMMAND "${Python3_EXECUTABLE}" -m unittest discover
         -s "${CMAKE_CURRENT_SOURCE_DIR}" -p "test_*.py")
if(CAN_ORIENTATION_ENABLE_AMD)
    add_test(NAME can_orientation_acceptance COMMAND "${Python3_EXECUTABLE}"
             "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
             "$<TARGET_FILE:can_orientation_sample>" "$<TARGET_FILE:can_orientation_can_axis_customlib>"
             "${CAN_ORIENTATION_ROOT}" "${CMAKE_BINARY_DIR}/gst-plugins")
    set_tests_properties(can_orientation_acceptance PROPERTIES TIMEOUT 600 LABELS hardware
                         RUN_SERIAL TRUE
                         ENVIRONMENT "HIP_VISIBLE_DEVICES=0;GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
else()
    mainstream_opt_in_tests(CAN_ORIENTATION_ENABLE_AMD can_orientation_acceptance)
endif()
