# packet A11 — NvMOT SORT (CPU)
add_library(nvmot_sort STATIC nvmot_sort.cpp)
set_target_properties(nvmot_sort PROPERTIES CXX_STANDARD 17)
target_include_directories(nvmot_sort PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes
                           PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(nvmot_sort PRIVATE -Wall -Wextra -Werror)
