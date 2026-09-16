# seam headers (frozen by A8): surface + inference provider interfaces
add_library(surface_headers INTERFACE)
target_include_directories(surface_headers INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
add_library(provider_headers INTERFACE)
target_include_directories(provider_headers INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../../infer)
