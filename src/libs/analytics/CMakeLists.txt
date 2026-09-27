# packet nvdsanalytics — GREEN port of src/utils/nvds_analytics (CPU)
# + #352: key-file config (LC / DIR groups) and user-meta fill helpers.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ANALYTICS_DEPS REQUIRED IMPORTED_TARGET glib-2.0 gstreamer-1.0)
add_library(nvds_analytics STATIC nvds_analytics.cpp nvds_analytics_config.cpp
                                  nvds_analytics_meta_fill.cpp nvds_analytics_overcrowding.cpp)
target_include_directories(nvds_analytics PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
                                                 ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes)
# nvds_analytics_meta.h (public, frozen) includes <gst/gst.h>.
target_link_libraries(nvds_analytics PUBLIC PkgConfig::ANALYTICS_DEPS)
target_compile_options(nvds_analytics PRIVATE -Wall -Wextra)
set_target_properties(nvds_analytics PROPERTIES POSITION_INDEPENDENT_CODE ON
                      CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
