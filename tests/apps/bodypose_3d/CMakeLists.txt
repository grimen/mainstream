# CPU compile boundary for unchanged pose input and payload components.
find_package(PkgConfig REQUIRED)
pkg_check_modules(BODYPOSE_3D_GLIB REQUIRED IMPORTED_TARGET glib-2.0)
get_filename_component(BODYPOSE_3D_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(BODYPOSE_3D_APP_DIR "${BODYPOSE_3D_REPO_ROOT}/examples/nvidia/deepstream_reference_apps/deepstream-bodypose-3d")
add_library(bodypose_3d_pose_input_compile OBJECT
    "${BODYPOSE_3D_APP_DIR}/sources/nvdsinfer_custom_impl_BodyPose3DNet/nvdsinitinputlayers_BodyPose3DNet.cpp")
target_compile_features(bodypose_3d_pose_input_compile PRIVATE cxx_std_14)
target_include_directories(bodypose_3d_pose_input_compile PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${BODYPOSE_3D_REPO_ROOT}/includes"
    "${BODYPOSE_3D_REPO_ROOT}/src/libs/gstelements/nvinfer")
target_link_libraries(bodypose_3d_pose_input_compile PRIVATE PkgConfig::BODYPOSE_3D_GLIB)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME bodypose_3d_contract
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_SOURCE_DIR}" -p test_contract.py)
add_test(NAME bodypose_3d_fixture
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_fixture.py")

set(BODYPOSE_3D_FIXTURE "${BODYPOSE_3D_REPO_ROOT}/tests/fixtures/bodypose_3d")
option(BODYPOSE_3D_ENABLE_AMD "Register AMD bodypose acceptance" OFF)
if(BODYPOSE_3D_ENABLE_AMD)
  if(NOT TARGET gstnvinfer OR NOT TARGET nvds_nvdcf OR NOT TARGET nvdsgst_meta)
    message(FATAL_ERROR "BODYPOSE_3D_ENABLE_AMD requires the mainstream src build")
  endif()
  set(BODYPOSE_3D_EIGEN_TGZ "${CMAKE_BINARY_DIR}/eigen-3.4.0.tar.gz")
  set(BODYPOSE_3D_EIGEN_ROOT "${CMAKE_BINARY_DIR}/eigen-3.4.0")
  if(NOT EXISTS "${BODYPOSE_3D_EIGEN_ROOT}/Eigen/Dense")
    file(DOWNLOAD
      "https://gitlab.com/libeigen/eigen/-/archive/3.4.0/eigen-3.4.0.tar.gz"
      "${BODYPOSE_3D_EIGEN_TGZ}"
      EXPECTED_HASH SHA256=8586084f71f9bde545ee7fa6d00288b264a2b7ac3607b974e54d13e7162c1c72
      SHOW_PROGRESS)
    execute_process(
      COMMAND "${CMAKE_COMMAND}" -E tar xf "${BODYPOSE_3D_EIGEN_TGZ}"
      WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
      COMMAND_ERROR_IS_FATAL ANY)
  endif()
  pkg_check_modules(BODYPOSE_3D_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
  add_executable(bodypose_3d_bodypose_app
    "${BODYPOSE_3D_APP_DIR}/sources/deepstream_pose_estimation_app.cpp")
  target_include_directories(bodypose_3d_bodypose_app BEFORE PRIVATE
    "${BODYPOSE_3D_REPO_ROOT}/src/libs/gstelements/nvinfer"
    "${BODYPOSE_3D_REPO_ROOT}/includes"
    "${BODYPOSE_3D_REPO_ROOT}/src/apps/common/includes"
    "${BODYPOSE_3D_EIGEN_ROOT}")
  target_compile_features(bodypose_3d_bodypose_app PRIVATE cxx_std_17)
  target_compile_definitions(bodypose_3d_bodypose_app PRIVATE _GNU_SOURCE DS_VERSION_MAJOR=9 DS_VERSION_MINOR=1)
  target_compile_options(bodypose_3d_bodypose_app PRIVATE -w)
  target_link_libraries(bodypose_3d_bodypose_app PRIVATE PkgConfig::BODYPOSE_3D_GST
    nvdsgst_meta nvds_meta ms_cudart m dl)
  set_target_properties(bodypose_3d_bodypose_app PROPERTIES OUTPUT_NAME deepstream-bodypose-3d)
  add_dependencies(bodypose_3d_bodypose_app gstnvmultistream gstnvinfer gstnvtracker
    gstnvvideoconvert gstnvdsosd gstnvmsgconv gstnvmsgbroker nvds_nvdcf)

  add_test(NAME bodypose_3d_amd_acceptance
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
            "$<TARGET_FILE:bodypose_3d_bodypose_app>")
  set_tests_properties(bodypose_3d_amd_acceptance PROPERTIES
    TIMEOUT 600
    RUN_SERIAL TRUE
    LABELS hardware
    ENVIRONMENT "BODYPOSE_3D_ENABLE_AMD=1;BODYPOSE_3D_PLUGIN_DIR=${CMAKE_BINARY_DIR}/gst-plugins;BODYPOSE_3D_TRACKER_LIB=$<TARGET_FILE:nvds_nvdcf>;BODYPOSE_3D_TRACKER_CONFIG=${BODYPOSE_3D_REPO_ROOT}/src/libs/tracker/nvdcf/config_tracker_NvDCF.yml")
else()
  add_test(NAME bodypose_3d_amd_acceptance
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py")
  set_tests_properties(bodypose_3d_amd_acceptance PROPERTIES
    SKIP_REGULAR_EXPRESSION "^SKIP: AMD body-pose acceptance" TIMEOUT 120)
endif()
