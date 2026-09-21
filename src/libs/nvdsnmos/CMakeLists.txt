# packet nvdsnmos — IS-04 node HTTP implementing includes/nvdsnmos.h
# nmos-cpp is not packagable without sudo; self-contained POSIX HTTP.
find_package(Threads REQUIRED)

add_library(nvdsnmos STATIC nvdsnmos.c)
target_include_directories(nvdsnmos PUBLIC ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(nvdsnmos PUBLIC NVDSNMOS_STATIC)
target_link_libraries(nvdsnmos PUBLIC Threads::Threads)
target_compile_options(nvdsnmos PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvdsnmos PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(nvdsnmos_shared SHARED nvdsnmos.c)
target_include_directories(nvdsnmos_shared PUBLIC ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(nvdsnmos_shared PRIVATE NVDSNMOS_EXPORTS)
target_link_libraries(nvdsnmos_shared PUBLIC Threads::Threads)
target_compile_options(nvdsnmos_shared PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvdsnmos_shared PROPERTIES OUTPUT_NAME nvdsnmos
                      POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
