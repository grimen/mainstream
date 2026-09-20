# packet nvdsanalytics — GREEN port of src/utils/nvds_analytics (CPU)
add_library(nvds_analytics STATIC nvds_analytics.cpp)
target_include_directories(nvds_analytics PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nvds_analytics PRIVATE -Wall -Wextra)
set_target_properties(nvds_analytics PROPERTIES POSITION_INDEPENDENT_CODE ON
                      CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
