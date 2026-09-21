# packet nvdeepsort (#196) — NvMOT DeepSORT (CPU histogram ReID; optional MGX)
set(DS_SRCS nvmot_deepsort.cpp reid_migraphx.cpp)

add_library(nvmot_deepsort STATIC ${DS_SRCS})
set_target_properties(nvmot_deepsort PROPERTIES CXX_STANDARD 17 POSITION_INDEPENDENT_CODE ON)
target_include_directories(
  nvmot_deepsort PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_SOURCE_DIR}/../../infer/providers)
target_compile_options(nvmot_deepsort PRIVATE -Wall -Wextra -Werror)
target_link_libraries(nvmot_deepsort PUBLIC provider_migraphx)

add_library(nvds_nvmot_deepsort SHARED ${DS_SRCS})
set_target_properties(
  nvds_nvmot_deepsort
  PROPERTIES CXX_STANDARD 17
             OUTPUT_NAME nvds_nvmot_deepsort
             LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/libs
             POSITION_INDEPENDENT_CODE ON)
target_include_directories(
  nvds_nvmot_deepsort PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_SOURCE_DIR}/../../infer/providers)
target_compile_options(nvds_nvmot_deepsort PRIVATE -Wall -Wextra -Werror)
target_link_libraries(nvds_nvmot_deepsort PRIVATE provider_migraphx)
