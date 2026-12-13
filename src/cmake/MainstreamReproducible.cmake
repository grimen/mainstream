# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Path-independent artifacts. Acceptance manifests pin the SHA-256 of some
# built files, so those files must have the same bytes in every checkout and
# build directory. Three things put a path into a binary:
#
#   * clang's HIP compilation-unit id (the __hip_cuid_<hash> symbol and the
#     device fat binary). By default clang hashes the absolute source path and
#     the command line, include directories included. Each HIP source gets an
#     explicit -cuid instead: a hash of its path relative to the repository.
#     It is still unique per source, which is what the id is for.
#   * debug info and __FILE__. -fdebug-prefix-map and -fmacro-prefix-map
#     rewrite the repository and build paths. -fprofile-prefix-map is not
#     used, so coverage data keeps absolute source paths for gcovr.
#   * the build RUNPATH. BUILD_RPATH_USE_ORIGIN makes the entries that point
#     into the build tree $ORIGIN-relative. Install RPATHs do not change.
#
# tests/tools/reproducible_pins builds every pinned target from two paths and
# compares the bytes.

get_filename_component(MAINSTREAM_REPRODUCIBLE_REPO "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)

function(mainstream_reproducible_artifact)
    foreach(target IN LISTS ARGN)
        # Last matching map wins in GCC and clang; the build tree may sit inside
        # the repository, so it comes second.
        set(maps "${MAINSTREAM_REPRODUCIBLE_REPO}=." "${CMAKE_BINARY_DIR}=build")
        foreach(map IN LISTS maps)
            target_compile_options(
                ${target} PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX,HIP>:-fdebug-prefix-map=${map}>"
                                  "$<$<COMPILE_LANGUAGE:C,CXX,HIP>:-fmacro-prefix-map=${map}>")
        endforeach()
        set_target_properties(${target} PROPERTIES BUILD_RPATH_USE_ORIGIN ON)
        get_target_property(source_dir ${target} SOURCE_DIR)
        get_target_property(sources ${target} SOURCES)
        foreach(source IN LISTS sources)
            if(source MATCHES "^\\$<")
                continue()
            endif()
            get_filename_component(path "${source}" ABSOLUTE BASE_DIR "${source_dir}")
            get_source_file_property(language "${path}" LANGUAGE)
            if(NOT language STREQUAL "HIP" AND NOT path MATCHES "\\.(cu|hip)$")
                continue()
            endif()
            file(RELATIVE_PATH relative "${MAINSTREAM_REPRODUCIBLE_REPO}" "${path}")
            string(SHA256 digest "${relative}")
            string(SUBSTRING "${digest}" 0 16 cuid)
            set_property(SOURCE "${path}" APPEND PROPERTY COMPILE_OPTIONS
                                                          "$<$<COMPILE_LANGUAGE:HIP>:-cuid=${cuid}>")
        endforeach()
    endforeach()
endfunction()
