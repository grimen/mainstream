add_executable(test_nvds_otel test_nvds_otel.c)
target_link_libraries(test_nvds_otel PRIVATE nvds_otel)
target_compile_options(test_nvds_otel PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvds_otel COMMAND test_nvds_otel)
set_tests_properties(nvds_otel PROPERTIES TIMEOUT 15)

# OTLP/HTTP JSON contract (payload shape, DS instruments, env, periodic export)
add_executable(test_nvds_otel_otlp test_nvds_otel_otlp.c)
target_link_libraries(test_nvds_otel_otlp PRIVATE nvds_otel m)
target_compile_options(test_nvds_otel_otlp PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvds_otel_otlp COMMAND test_nvds_otel_otlp)
set_tests_properties(nvds_otel_otlp PROPERTIES TIMEOUT 60)

# G10–G11: HTTPS (OpenSSL + OTEL certificate env) and console exporter.
add_executable(test_nvds_otel_tls test_nvds_otel_tls.c)
target_link_libraries(test_nvds_otel_tls PRIVATE nvds_otel)
target_compile_options(test_nvds_otel_tls PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvds_otel_tls COMMAND test_nvds_otel_tls)
set_tests_properties(nvds_otel_tls PROPERTIES TIMEOUT 60)

# Fault-injection & edge-case contracts for Prometheus HTTP, OTLP/TLS, and lifecycle.
add_executable(test_nvds_otel_faults test_nvds_otel_faults.c)
target_link_libraries(test_nvds_otel_faults PRIVATE nvds_otel)
target_compile_options(test_nvds_otel_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_nvds_otel_faults
    PRIVATE
    -Wl,--wrap=calloc
    -Wl,--wrap=malloc
    -Wl,--wrap=realloc
    -Wl,--wrap=strdup
    -Wl,--wrap=socket
    -Wl,--wrap=connect
    -Wl,--wrap=getsockname
    -Wl,--wrap=poll
    -Wl,--wrap=accept
    -Wl,--wrap=send
    -Wl,--wrap=getaddrinfo
    -Wl,--wrap=pthread_create
    -Wl,--wrap=fwrite
    -Wl,--wrap=SSL_CTX_new
    -Wl,--wrap=SSL_CTX_load_verify_locations
    -Wl,--wrap=SSL_CTX_set_default_verify_paths
    -Wl,--wrap=SSL_new
    -Wl,--wrap=SSL_ctrl
    -Wl,--wrap=X509_VERIFY_PARAM_set1_ip_asc
    -Wl,--wrap=SSL_set1_host
    -Wl,--wrap=SSL_set1_dnsname
    -Wl,--wrap=SSL_connect
    -Wl,--wrap=SSL_write)
add_test(NAME nvds_otel_faults COMMAND test_nvds_otel_faults)
set_tests_properties(nvds_otel_faults PROPERTIES TIMEOUT 60)
