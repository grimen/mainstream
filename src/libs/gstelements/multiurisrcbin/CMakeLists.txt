# nvmultiurisrcbin — N × nvurisrcbin → nvstreammux + stream REST (DS 9.1 names)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)

# REST backend (rest.h): nvds_rest_server whenever it is built (it needs
# jsoncpp, same check as src/libs/nvds_rest_server), else the minimal
# stream add/remove fallback in rest.c. nvds_rest_server is declared later
# in src/libs; target_link_libraries resolves it at generate time.
pkg_check_modules(MULTIURI_JSONCPP QUIET jsoncpp)
if(MULTIURI_JSONCPP_FOUND)
    set(MULTIURI_REST_SRC rest_nvds.cpp)
else()
    set(MULTIURI_REST_SRC rest.c)
endif()

add_library(gstelements_multiurisrcbin STATIC gstnvmultiurisrcbin.c ${MULTIURI_REST_SRC})
target_include_directories(gstelements_multiurisrcbin PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_multiurisrcbin PUBLIC PkgConfig::GST nvdsgst_meta)
if(MULTIURI_JSONCPP_FOUND)
    target_link_libraries(gstelements_multiurisrcbin PUBLIC nvds_rest_server nvdsgst_customevent)
    set_target_properties(gstelements_multiurisrcbin PROPERTIES CXX_STANDARD 17
                          CXX_STANDARD_REQUIRED ON)
endif()
target_compile_options(gstelements_multiurisrcbin PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_multiurisrcbin PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvmultiurisrcbin MODULE plugin.c)
target_link_libraries(gstnvmultiurisrcbin PRIVATE gstelements_multiurisrcbin)
set_target_properties(gstnvmultiurisrcbin PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
if(MULTIURI_JSONCPP_FOUND)
    set_target_properties(gstnvmultiurisrcbin PROPERTIES LINKER_LANGUAGE CXX)
endif()
