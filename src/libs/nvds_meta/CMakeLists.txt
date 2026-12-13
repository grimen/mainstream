# libnvds_meta (clean-room, contract: includes/nvdsmeta.h). mainstream patch (patches/nvds-version.patch):
# provide the public version API alongside metadata.
find_package(PkgConfig REQUIRED)
pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0 gmodule-2.0)
add_library(nvds_meta STATIC nvds_meta.c nvds_version.c)
set_target_properties(nvds_meta PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(nvds_meta PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes)
target_link_libraries(nvds_meta PUBLIC PkgConfig::GLIB)
target_compile_options(nvds_meta PRIVATE -Wall -Wextra -Werror)
# Linked into binaries whose SHA-256 acceptance manifests pin (__FILE__ paths).
mainstream_reproducible_artifact(nvds_meta)
