# packet deepstream-app / test5 (Phase 4, #208 #378) — deepstream-app config → graph of OUR elements
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
pkg_check_modules(YAMLCPP REQUIRED IMPORTED_TARGET yaml-cpp)
add_library(mainstream_app STATIC mainstream_app.c mainstream_app_yaml.cpp)
target_include_directories(mainstream_app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
                           PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(mainstream_app PUBLIC PkgConfig::GST nvds_yml_parser nvdsgst_meta nvds_meta
                      PRIVATE PkgConfig::YAMLCPP ${CMAKE_DL_LIBS})
target_compile_options(mainstream_app PRIVATE -Wall -Wextra -Werror)
set_target_properties(mainstream_app PROPERTIES POSITION_INDEPENDENT_CODE ON LINKER_LANGUAGE CXX
                      CXX_STANDARD 17)

add_executable(deepstream-app deepstream_app_main.c)
target_link_libraries(deepstream-app PRIVATE mainstream_app)
target_include_directories(deepstream-app PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(deepstream-app PRIVATE -Wall -Wextra -Werror)
set_target_properties(deepstream-app PROPERTIES LINKER_LANGUAGE CXX)
add_dependencies(deepstream-app gstnvvideoconvert gstnvmultistream gstnvinfer gstnvtracker
                 gstnvdsosd gstnvmultistreamtiler gstnvurisrcbin gstnvv4l2dec gstnvv4l2enc
                 gstnveglglessink)

# Same config runner as deepstream-app. The MV3DT sample invokes this name.
add_executable(deepstream-test5-app deepstream_app_main.c)
target_link_libraries(deepstream-test5-app PRIVATE mainstream_app)
target_include_directories(deepstream-test5-app PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(deepstream-test5-app PRIVATE -Wall -Wextra -Werror)
set_target_properties(deepstream-test5-app PROPERTIES LINKER_LANGUAGE CXX)
add_dependencies(deepstream-test5-app gstnvvideoconvert gstnvmultistream gstnvinfer gstnvtracker
                 gstnvdsosd gstnvmultistreamtiler gstnvurisrcbin gstnvv4l2dec gstnvv4l2enc
                 gstnveglglessink gstnvmsgconv gstnvmsgbroker)
