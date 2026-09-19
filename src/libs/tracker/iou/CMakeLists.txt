# packet A2 — NvMOT IOU tracker (CPU-only; contract: includes/nvdstracker.h)
add_library(nvmot_iou STATIC nvmot_iou.cpp)
set_target_properties(nvmot_iou PROPERTIES CXX_STANDARD 17 POSITION_INDEPENDENT_CODE ON)
target_include_directories(nvmot_iou PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes)
target_compile_options(nvmot_iou PRIVATE -Wall -Wextra -Werror)

# gst-nvtracker dlopens libnvds_nvmot_iou.so (ll-lib-file=). Static .a stays for
# linker-oracle (abi/nvmot_iou.sym).
add_library(nvds_nvmot_iou SHARED nvmot_iou.cpp)
set_target_properties(nvds_nvmot_iou PROPERTIES CXX_STANDARD 17 OUTPUT_NAME nvds_nvmot_iou
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/libs)
target_include_directories(nvds_nvmot_iou PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes)
target_compile_options(nvds_nvmot_iou PRIVATE -Wall -Wextra -Werror)
