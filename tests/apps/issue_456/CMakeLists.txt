# Packet 456 local targets; A0 registers this directory in tests/CMakeLists.txt.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ISSUE456_DEPS REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0 gstreamer-base-1.0 yaml-cpp)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(ISSUE456_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(ISSUE456_APP_DIR "${ISSUE456_ROOT}/src/apps/sample_apps/deepstream-can-orientation-app")
set_source_files_properties("${ISSUE456_APP_DIR}/deepstream_can_main.cpp"
                            "${ISSUE456_APP_DIR}/deepstream_can_context.cpp"
                            PROPERTIES COMPILE_OPTIONS "-w")
add_library(issue456_can_axis_customlib MODULE can_axis_customlib.c axis_math.c)
target_include_directories(issue456_can_axis_customlib PRIVATE
                           "${ISSUE456_ROOT}/includes"
                           "${ISSUE456_ROOT}/src/libs/gstelements/videotemplate")
target_link_libraries(issue456_can_axis_customlib PRIVATE PkgConfig::ISSUE456_DEPS
                      nvdsgst_meta nvds_meta m)
if(TARGET nvbufsurface)
    target_link_libraries(issue456_can_axis_customlib PRIVATE nvbufsurface)
endif()
target_compile_options(issue456_can_axis_customlib PRIVATE -Wall -Wextra -Werror)
set_target_properties(issue456_can_axis_customlib PROPERTIES PREFIX ""
                      OUTPUT_NAME "issue456_can_axis_customlib")

add_executable(issue456_sample "${ISSUE456_APP_DIR}/deepstream_can_main.cpp"
               "${ISSUE456_APP_DIR}/deepstream_can_context.cpp" observe.cpp)
target_include_directories(issue456_sample PRIVATE "${ISSUE456_ROOT}/includes"
                           "${ISSUE456_ROOT}/src/libs")
target_link_libraries(issue456_sample PRIVATE PkgConfig::ISSUE456_DEPS nvdsgst_meta nvds_meta
                      m ${CMAKE_DL_LIBS} pthread)
target_compile_features(issue456_sample PRIVATE cxx_std_17)
target_link_options(issue456_sample PRIVATE -Wl,--wrap=gst_pad_add_probe)

# Off in the CPU gate so a missing opt-in cannot SKIP-succeed. The host AMD
# configure turns it on and links a real HIP device query instead of the abort stub.
option(ISSUE_456_ENABLE_AMD "Register Issue 456 AMD device acceptance" OFF)
if(ISSUE_456_ENABLE_AMD)
    target_compile_definitions(issue456_can_axis_customlib PRIVATE ISSUE456_HAVE_HIP=1)
    target_include_directories(issue456_can_axis_customlib PRIVATE /opt/rocm/include)
    target_link_libraries(issue456_can_axis_customlib PRIVATE /opt/rocm/lib/libamdhip64.so)
    add_library(issue456_cuda_hip_guard OBJECT cuda_hip_guard.cpp)
    target_include_directories(issue456_cuda_hip_guard PRIVATE /opt/rocm/include)
    target_compile_definitions(issue456_cuda_hip_guard PRIVATE __HIP_PLATFORM_AMD__=1)
    target_compile_features(issue456_cuda_hip_guard PRIVATE cxx_std_17)
    target_sources(issue456_sample PRIVATE $<TARGET_OBJECTS:issue456_cuda_hip_guard>)
    target_include_directories(issue456_sample BEFORE PRIVATE
                               "${CMAKE_CURRENT_SOURCE_DIR}/cuda-stub")
    target_link_libraries(issue456_sample PRIVATE /opt/rocm/lib/libamdhip64.so)
    set_target_properties(issue456_sample PROPERTIES OUTPUT_NAME deepstream-can-orientation-app)
else()
    target_sources(issue456_sample PRIVATE cuda_compile_stub.cpp)
    target_compile_definitions(issue456_sample PRIVATE NDEBUG)
    target_include_directories(issue456_sample PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/cuda-stub")
    set_target_properties(issue456_sample PROPERTIES OUTPUT_NAME deepstream-can-orientation-app-cpu-stub)
endif()

add_executable(issue456_test_axis test_axis.c axis_math.c)
target_link_libraries(issue456_test_axis PRIVATE m)
target_compile_options(issue456_test_axis PRIVATE -Wall -Wextra -Werror)
add_test(NAME issue456_axis_contract COMMAND issue456_test_axis
         "${ISSUE456_ROOT}/tests/fixtures/issue_456/can_axes.grey")
add_test(NAME issue456_capture_contract COMMAND "${Python3_EXECUTABLE}" -m unittest discover
         -s "${CMAKE_CURRENT_SOURCE_DIR}" -p "test_*.py")
if(ISSUE_456_ENABLE_AMD)
    add_test(NAME issue456_acceptance COMMAND "${Python3_EXECUTABLE}"
             "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
             "$<TARGET_FILE:issue456_sample>" "$<TARGET_FILE:issue456_can_axis_customlib>"
             "${ISSUE456_ROOT}" "${CMAKE_BINARY_DIR}/gst-plugins")
    set_tests_properties(issue456_acceptance PROPERTIES TIMEOUT 600 LABELS hardware
                         RUN_SERIAL TRUE
                         ENVIRONMENT "HIP_VISIBLE_DEVICES=0;GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
endif()
