# packet deepstream-app / test5 (Phase 4) — YAML-driven graph using OUR elements
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
add_library(mainstream_app STATIC mainstream_app.c)
target_include_directories(mainstream_app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
                           PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(mainstream_app PUBLIC PkgConfig::GST nvds_yml_parser nvdsgst_meta nvds_meta)
target_compile_options(mainstream_app PRIVATE -Wall -Wextra -Werror)
set_target_properties(mainstream_app PROPERTIES POSITION_INDEPENDENT_CODE ON LINKER_LANGUAGE CXX)

add_executable(deepstream-app deepstream_app_main.c)
target_link_libraries(deepstream-app PRIVATE mainstream_app)
target_compile_options(deepstream-app PRIVATE -Wall -Wextra -Werror)
set_target_properties(deepstream-app PROPERTIES LINKER_LANGUAGE CXX)
add_dependencies(deepstream-app gstnvvideoconvert gstnvmultistream gstnvinfer gstnvtracker
                 gstnvdsosd gstnvmultistreamtiler gstnvurisrcbin gstnvv4l2dec)
