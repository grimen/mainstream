# packet nvdsnmos — IS-04 node HTTP implementing includes/nvdsnmos.h
# nmos-cpp is not packagable without sudo; self-contained POSIX HTTP.
find_package(Threads REQUIRED)

add_library(nvdsnmos STATIC nvdsnmos.c)
target_include_directories(nvdsnmos PUBLIC ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(nvdsnmos PUBLIC NVDSNMOS_STATIC)
target_link_libraries(nvdsnmos PUBLIC Threads::Threads)
# test_nvdsnmos_faults fails realloc through -Wl,--wrap. At -O2/-O3 GCC 16
# folds the first post-list realloc(NULL, n) into malloc(n), which the
# realloc stand-in never sees.
target_compile_options(nvdsnmos PRIVATE -Wall -Wextra -Werror -fno-builtin-realloc)
set_target_properties(nvdsnmos PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(nvdsnmos_shared SHARED nvdsnmos.c)
target_include_directories(nvdsnmos_shared PUBLIC ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(nvdsnmos_shared PRIVATE NVDSNMOS_EXPORTS)
target_link_libraries(nvdsnmos_shared PUBLIC Threads::Threads)
target_compile_options(nvdsnmos_shared PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvdsnmos_shared PROPERTIES OUTPUT_NAME nvdsnmos
                      POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)

# DNS-SD uses the system Avahi daemon when it is present. Unicast fallback
# (res_search) is always linked. The frozen header has no registry address.
find_package(PkgConfig REQUIRED)
pkg_check_modules(AVAHI_CLIENT avahi-client)
foreach(tgt nvdsnmos nvdsnmos_shared)
  target_link_libraries(${tgt} PUBLIC resolv)
  if(AVAHI_CLIENT_FOUND)
    target_compile_definitions(${tgt} PRIVATE NVDSNMOS_HAVE_AVAHI)
    target_include_directories(${tgt} PRIVATE ${AVAHI_CLIENT_INCLUDE_DIRS})
    target_link_libraries(${tgt} PUBLIC ${AVAHI_CLIENT_LIBRARIES})
  endif()
endforeach()
