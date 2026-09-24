find_package(PkgConfig REQUIRED)
pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0)
pkg_check_modules(JSONGLIB QUIET IMPORTED_TARGET json-glib-1.0)
pkg_check_modules(PROTOBUFC QUIET libprotobuf-c)
if(NOT PROTOBUFC_FOUND)
    pkg_check_modules(PROTOBUFC QUIET protobuf-c)
endif()
pkg_check_modules(PROTOBUF QUIET protobuf)
pkg_check_modules(YAML REQUIRED IMPORTED_TARGET yaml-cpp)

add_library(nvds_msgconv STATIC nvmsgconv.c msgconv_config.c msgconv_config_yaml.cpp msgconv_json.c
                               msgconv_schema_full.c nvds_event_msg.pb-c.c)
target_include_directories(nvds_msgconv PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
                           ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(nvds_msgconv PUBLIC PkgConfig::GLIB nvds_meta PRIVATE PkgConfig::YAML)
target_compile_options(nvds_msgconv PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvds_msgconv PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(JSONGLIB_FOUND)
    message(STATUS "nvmsgconv: json-glib enabled")
    target_compile_definitions(nvds_msgconv PRIVATE MAINSTREAM_HAVE_JSON_GLIB=1)
    target_link_libraries(nvds_msgconv PUBLIC PkgConfig::JSONGLIB)
else()
    message(STATUS "nvmsgconv: json-glib not found; GString JSON fallback")
endif()

# Wire format is the checked-in nvds_event_msg.pb-c.c (proto3). Optional
# protobuf-c / libprotobuf are detected but not required at test time.
if(PROTOBUFC_FOUND)
    message(STATUS "nvmsgconv: protobuf-c present (vendored proto3 codec)")
elseif(PROTOBUF_FOUND)
    message(STATUS "nvmsgconv: libprotobuf present (vendored proto3 codec)")
else()
    message(STATUS "nvmsgconv: using vendored proto3 codec (no protobuf pkg)")
endif()
