# packet nvds-otel — Prometheus /metrics + optional OTLP/HTTP JSON
find_package(Threads REQUIRED)
add_library(nvds_otel STATIC nvds_otel.c)
target_include_directories(nvds_otel PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nvds_otel PUBLIC Threads::Threads)
target_compile_options(nvds_otel PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvds_otel PROPERTIES POSITION_INDEPENDENT_CODE ON)
