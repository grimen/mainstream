add_executable(test_gst_plugins test_gst_plugins.c)
target_link_libraries(test_gst_plugins PRIVATE PkgConfig::GST)
# PkgConfig::GST may not be in this dir — pull gstreamer here
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
target_link_libraries(test_gst_plugins PRIVATE PkgConfig::GST)
target_compile_options(test_gst_plugins PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_gst_plugins PRIVATE
    GST_PLUGIN_DIR="$<TARGET_FILE_DIR:gstnvvideoconvert>")
add_dependencies(test_gst_plugins gstnvvideoconvert gstnvmultistream gstnvdsosd gstnvv4l2enc
                 gstnvv4l2dec gstnvinfer gstnvinferserver gstnvtracker gstnveglglessink gstnvimage)
add_test(NAME gst_plugins COMMAND test_gst_plugins)
