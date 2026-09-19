# A5: nvinfer config parser-execution harness (fork parsers, CPU, no GPU)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GLIB REQUIRED glib-2.0)
pkg_check_modules(GST REQUIRED gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
pkg_check_modules(YAML_CPP REQUIRED yaml-cpp)

get_filename_component(REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)

set(NVINFER_PARSER_SRCS
    ${CMAKE_SOURCE_DIR}/gst-plugins/gst-nvinfer/gstnvinfer_property_parser.cpp
    ${CMAKE_SOURCE_DIR}/gst-plugins/gst-nvinfer/gstnvinfer_yaml_parser.cpp
    ${CMAKE_SOURCE_DIR}/utils/nvdsinfer/nvdsinfer_dynamic_properties.cpp)

# Fork parser TUs: compile unmodified. Do not promote their warnings to errors.
set_source_files_properties(${NVINFER_PARSER_SRCS} PROPERTIES
    COMPILE_FLAGS "-w -Wno-error")

add_executable(test_nvinfer_config_corpus
    test_corpus.cpp
    parse_host.cpp
    stubs/cpu_support.cpp
    ${NVINFER_PARSER_SRCS})

target_include_directories(test_nvinfer_config_corpus PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CMAKE_SOURCE_DIR}/gst-plugins/gst-nvinfer
    ${REPO_ROOT}/includes
    ${GLIB_INCLUDE_DIRS}
    ${GST_INCLUDE_DIRS}
    ${YAML_CPP_INCLUDE_DIRS})

target_compile_definitions(test_nvinfer_config_corpus PRIVATE
    FIXTURE_DIR="${REPO_ROOT}/tests/fixtures/nvinfer-config"
    KEYLIST_PATH="${REPO_ROOT}/docs/research/contracts/nvinfer-config-keys.txt"
    FUZZ_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fuzz")

target_compile_options(test_nvinfer_config_corpus PRIVATE
    -Wall -Wextra -Wno-deprecated-declarations
    -Wno-missing-field-initializers -Wno-non-c-typedef-for-linkage)
target_compile_options(test_nvinfer_config_corpus PRIVATE
    ${GLIB_CFLAGS_OTHER} ${GST_CFLAGS_OTHER} ${YAML_CPP_CFLAGS_OTHER})

target_link_libraries(test_nvinfer_config_corpus PRIVATE
    ${GLIB_LIBRARIES} ${GST_LIBRARIES} ${YAML_CPP_LIBRARIES})

add_test(NAME nvinfer_config_corpus COMMAND test_nvinfer_config_corpus)
