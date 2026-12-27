# Unmodified nvOCDR apps. The C++ source includes cuda_runtime_api.h, so it
# links ms_cudart. The open backend is libnvocdr_impl.so, not this binary.
if(TARGET nvdsgst_meta AND TARGET nvds_yml_parser AND TARGET ms_cudart)
  find_package(PkgConfig REQUIRED)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  pkg_check_modules(NVOCDR_APPS_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
  pkg_check_modules(NVOCDR_APPS_YAML REQUIRED IMPORTED_TARGET yaml-cpp)
  pkg_check_modules(NVOCDR_APPS_RTSP REQUIRED IMPORTED_TARGET gstreamer-rtsp-server-1.0)

  set(NVOCDR_APPS_REPO "${CMAKE_SOURCE_DIR}/..")
  set(NVOCDR_APPS_TAO "${NVOCDR_APPS_REPO}/src/apps/tao_apps/apps")

  add_executable(nvocdr_apps_nvocdr
    "${NVOCDR_APPS_TAO}/tao_others/deepstream-nvocdr-app/deepstream_nvocdr_app.cpp"
    "${NVOCDR_APPS_TAO}/tao_others/common/ds_yml_parse.cpp")
  set_source_files_properties(
    "${NVOCDR_APPS_TAO}/tao_others/deepstream-nvocdr-app/deepstream_nvocdr_app.cpp"
    "${NVOCDR_APPS_TAO}/tao_others/common/ds_yml_parse.cpp"
    PROPERTIES COMPILE_FLAGS "-w")
  target_include_directories(nvocdr_apps_nvocdr BEFORE PRIVATE
    "${NVOCDR_APPS_REPO}/includes"
    "${NVOCDR_APPS_REPO}/src/apps/common/includes"
    "${NVOCDR_APPS_TAO}/tao_others/common")
  target_compile_features(nvocdr_apps_nvocdr PRIVATE cxx_std_17)
  target_compile_definitions(nvocdr_apps_nvocdr PRIVATE _GNU_SOURCE)
  target_compile_options(nvocdr_apps_nvocdr PRIVATE -w)
  target_link_libraries(nvocdr_apps_nvocdr PRIVATE
    ms_cudart PkgConfig::NVOCDR_APPS_GST PkgConfig::NVOCDR_APPS_YAML PkgConfig::NVOCDR_APPS_RTSP
    nvdsgst_meta nvds_meta nvds_yml_parser m ${CMAKE_DL_LIBS})
  set_target_properties(nvocdr_apps_nvocdr PROPERTIES
    OUTPUT_NAME deepstream-nvocdr-app LINKER_LANGUAGE CXX)

  add_test(NAME nvocdr_apps_nvocdr
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_nvocdr.py
            --repo ${CMAKE_SOURCE_DIR}/..
            --build ${CMAKE_BINARY_DIR}
            --app ${CMAKE_CURRENT_BINARY_DIR}/deepstream-nvocdr-app
            --lib ${CMAKE_BINARY_DIR}/libs/nvocdr/libnvocdr_impl.so)
  set_tests_properties(nvocdr_apps_nvocdr PROPERTIES
    LABELS hardware
    TIMEOUT 600
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..)
endif()
