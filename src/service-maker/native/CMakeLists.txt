# Portable native Service Maker library for the upstream C++ samples (#444).
find_package(PkgConfig REQUIRED)
pkg_check_modules(SM_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0)
find_package(yaml-cpp REQUIRED)

add_library(nvds_service_maker SHARED
            object.cpp element.cpp pipeline.cpp metadata.cpp source_config.cpp)
target_compile_features(nvds_service_maker PUBLIC cxx_std_17)
target_include_directories(nvds_service_maker PUBLIC
                           ${CMAKE_CURRENT_SOURCE_DIR}/../includes
                           ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(nvds_service_maker PUBLIC PkgConfig::SM_GST yaml-cpp::yaml-cpp
                      nvdsgst_meta nvds_meta nvbufsurface)
set_target_properties(nvds_service_maker PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

# The upstream package config imports this archive even for apps that do not
# reference a utility symbol. Native utility implementations live in the shared
# library; the archive retains the upstream package's two-library layout.
add_library(nvds_service_maker_utils STATIC utils.cpp)
set_target_properties(nvds_service_maker_utils PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

install(TARGETS nvds_service_maker nvds_service_maker_utils
        LIBRARY DESTINATION lib COMPONENT service-maker
        ARCHIVE DESTINATION lib COMPONENT service-maker)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../includes/
        DESTINATION src/service-maker/includes COMPONENT service-maker)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/../includes/
        DESTINATION includes COMPONENT service-maker)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/../cmake/nvds_service_makerConfig.cmake
        DESTINATION src/service-maker/cmake COMPONENT service-maker)
