add_executable(test_nvds_otel test_nvds_otel.c)
target_link_libraries(test_nvds_otel PRIVATE nvds_otel)
target_compile_options(test_nvds_otel PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvds_otel COMMAND test_nvds_otel)
set_tests_properties(nvds_otel PROPERTIES TIMEOUT 15)

# #382: OTLP/HTTP JSON contract (payload shape, DS instruments, env, periodic export)
add_executable(test_nvds_otel_otlp test_nvds_otel_otlp.c)
target_link_libraries(test_nvds_otel_otlp PRIVATE nvds_otel m)
target_compile_options(test_nvds_otel_otlp PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvds_otel_otlp COMMAND test_nvds_otel_otlp)
set_tests_properties(nvds_otel_otlp PROPERTIES TIMEOUT 60)

# #382 G10–G11: HTTPS (OpenSSL + OTEL certificate env) and console exporter.
add_executable(test_nvds_otel_tls test_nvds_otel_tls.c)
target_link_libraries(test_nvds_otel_tls PRIVATE nvds_otel)
target_compile_options(test_nvds_otel_tls PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvds_otel_tls COMMAND test_nvds_otel_tls)
set_tests_properties(nvds_otel_tls PROPERTIES TIMEOUT 60)
