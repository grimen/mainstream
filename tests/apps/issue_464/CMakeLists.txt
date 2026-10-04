# #464 CPU compile boundary for unchanged pose input and payload components.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ISSUE464_GLIB REQUIRED IMPORTED_TARGET glib-2.0)
get_filename_component(ISSUE464_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(ISSUE464_APP_DIR "${ISSUE464_REPO_ROOT}/src/apps/reference_apps/deepstream-bodypose-3d")
add_library(issue_464_pose_input_compile OBJECT
    "${ISSUE464_APP_DIR}/sources/nvdsinfer_custom_impl_BodyPose3DNet/nvdsinitinputlayers_BodyPose3DNet.cpp")
target_compile_features(issue_464_pose_input_compile PRIVATE cxx_std_14)
target_include_directories(issue_464_pose_input_compile PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${ISSUE464_REPO_ROOT}/includes")
target_link_libraries(issue_464_pose_input_compile PRIVATE PkgConfig::ISSUE464_GLIB)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME issue_464_contract
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_SOURCE_DIR}" -p test_contract.py)
add_test(NAME issue_464_fixture
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_fixture.py")

set(ISSUE464_FIXTURE "${ISSUE464_REPO_ROOT}/tests/fixtures/issue_464")
option(ISSUE_464_ENABLE_AMD "Register Issue 464 AMD bodypose acceptance" OFF)
if(ISSUE_464_ENABLE_AMD)
  if(NOT TARGET gstnvinfer OR NOT TARGET nvds_nvdcf OR NOT TARGET nvdsgst_meta)
    message(FATAL_ERROR "ISSUE_464_ENABLE_AMD requires the mainstream src build")
  endif()
  set(ISSUE464_EIGEN_TGZ "${CMAKE_BINARY_DIR}/eigen-3.4.0.tar.gz")
  set(ISSUE464_EIGEN_ROOT "${CMAKE_BINARY_DIR}/eigen-3.4.0")
  if(NOT EXISTS "${ISSUE464_EIGEN_ROOT}/Eigen/Dense")
    file(DOWNLOAD
      "https://gitlab.com/libeigen/eigen/-/archive/3.4.0/eigen-3.4.0.tar.gz"
      "${ISSUE464_EIGEN_TGZ}"
      EXPECTED_HASH SHA256=8586084f71f9bde545ee7fa6d00288b264a2b7ac3607b974e54d13e7162c1c72
      SHOW_PROGRESS)
    execute_process(
      COMMAND "${CMAKE_COMMAND}" -E tar xf "${ISSUE464_EIGEN_TGZ}"
      WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
      COMMAND_ERROR_IS_FATAL ANY)
  endif()
  pkg_check_modules(ISSUE464_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
  add_executable(issue_464_bodypose_app
    "${ISSUE464_APP_DIR}/sources/deepstream_pose_estimation_app.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/amd_cuda_runtime_stub.cpp")
  target_include_directories(issue_464_bodypose_app BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${ISSUE464_REPO_ROOT}/includes"
    "${ISSUE464_REPO_ROOT}/src/apps/common/includes"
    "${ISSUE464_EIGEN_ROOT}")
  target_compile_features(issue_464_bodypose_app PRIVATE cxx_std_17)
  target_compile_definitions(issue_464_bodypose_app PRIVATE _GNU_SOURCE)
  target_compile_options(issue_464_bodypose_app PRIVATE -w)
  target_link_libraries(issue_464_bodypose_app PRIVATE PkgConfig::ISSUE464_GST
    nvdsgst_meta nvds_meta m dl)
  set_target_properties(issue_464_bodypose_app PROPERTIES OUTPUT_NAME deepstream-bodypose-3d)
  add_dependencies(issue_464_bodypose_app gstnvmultistream gstnvinfer gstnvtracker
    gstnvvideoconvert gstnvdsosd gstnvmsgconv gstnvmsgbroker nvds_nvdcf)

  add_library(issue_464_osd_probe SHARED "${CMAKE_CURRENT_SOURCE_DIR}/osd_probe.c")
  target_include_directories(issue_464_osd_probe PRIVATE "${ISSUE464_REPO_ROOT}/includes")
  target_link_libraries(issue_464_osd_probe PRIVATE PkgConfig::ISSUE464_GST nvdsgst_meta nvds_meta dl)
  target_compile_options(issue_464_osd_probe PRIVATE -Wall -Wextra -Werror)
  set_target_properties(issue_464_osd_probe PROPERTIES PREFIX "")

  add_test(NAME issue_464_amd_acceptance
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
            "$<TARGET_FILE:issue_464_bodypose_app>")
  set_tests_properties(issue_464_amd_acceptance PROPERTIES
    TIMEOUT 600
    RUN_SERIAL TRUE
    LABELS hardware
    ENVIRONMENT "ISSUE464_ENABLE_AMD=1;ISSUE464_OSD_PROBE=$<TARGET_FILE:issue_464_osd_probe>;ISSUE464_PLUGIN_DIR=${CMAKE_BINARY_DIR}/gst-plugins;ISSUE464_TRACKER_LIB=$<TARGET_FILE:nvds_nvdcf>;ISSUE464_TRACKER_CONFIG=${ISSUE464_REPO_ROOT}/src/libs/tracker/nvdcf/config_tracker_NvDCF.yml")
else()
  add_test(NAME issue_464_amd_acceptance
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py")
  set_tests_properties(issue_464_amd_acceptance PROPERTIES
    SKIP_REGULAR_EXPRESSION "^SKIP: #464 AMD body-pose acceptance" TIMEOUT 120)
endif()
