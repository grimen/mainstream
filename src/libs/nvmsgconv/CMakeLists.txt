find_package(PkgConfig REQUIRED)
pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0)
add_library(nvds_msgconv STATIC nvmsgconv.c)
target_include_directories(nvds_msgconv PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
                           ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(nvds_msgconv PUBLIC PkgConfig::GLIB nvds_meta)
target_compile_options(nvds_msgconv PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvds_msgconv PROPERTIES POSITION_INDEPENDENT_CODE ON)
