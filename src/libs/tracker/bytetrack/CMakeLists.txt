# packet A11 — NvMOT ByteTrack (CPU)
add_library(nvmot_bytetrack STATIC nvmot_bytetrack.cpp)
set_target_properties(nvmot_bytetrack PROPERTIES CXX_STANDARD 17)
target_include_directories(nvmot_bytetrack PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes
                           PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(nvmot_bytetrack PRIVATE -Wall -Wextra -Werror)
