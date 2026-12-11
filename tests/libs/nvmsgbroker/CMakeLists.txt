find_package(PkgConfig REQUIRED)
pkg_check_modules(RDKAFKA QUIET rdkafka)
pkg_check_modules(HIREDIS QUIET hiredis)
pkg_check_modules(RABBITMQ QUIET librabbitmq)
if(NOT RABBITMQ_FOUND)
    pkg_check_modules(RABBITMQ QUIET rabbitmq-c)
endif()
pkg_check_modules(MOSQUITTO QUIET libmosquitto)
if(NOT MOSQUITTO_FOUND)
    pkg_check_modules(MOSQUITTO QUIET mosquitto)
endif()
add_executable(test_nvmsgbroker test_nvmsgbroker.c)
target_link_libraries(test_nvmsgbroker PRIVATE nvds_msgbroker)
target_compile_options(test_nvmsgbroker PRIVATE -Wall -Wextra -Werror)
if(RDKAFKA_FOUND)
    target_compile_definitions(test_nvmsgbroker PRIVATE MAINSTREAM_HAVE_RDKAFKA=1)
endif()
if(HIREDIS_FOUND)
    target_compile_definitions(test_nvmsgbroker PRIVATE MAINSTREAM_HAVE_HIREDIS=1)
endif()
if(RABBITMQ_FOUND)
    target_compile_definitions(test_nvmsgbroker PRIVATE MAINSTREAM_HAVE_RABBITMQ=1)
endif()
if(MOSQUITTO_FOUND)
    target_compile_definitions(test_nvmsgbroker PRIVATE MAINSTREAM_HAVE_MOSQUITTO=1)
endif()
add_test(NAME nvmsgbroker COMMAND test_nvmsgbroker)

add_executable(test_nvmsgbroker_live test_nvmsgbroker_live.c)
target_link_libraries(test_nvmsgbroker_live PRIVATE nvds_msgbroker)
target_compile_options(test_nvmsgbroker_live PRIVATE -Wall -Wextra -Werror)
if(RDKAFKA_FOUND)
    target_compile_definitions(test_nvmsgbroker_live PRIVATE MAINSTREAM_HAVE_RDKAFKA=1)
endif()
if(HIREDIS_FOUND)
    target_compile_definitions(test_nvmsgbroker_live PRIVATE MAINSTREAM_HAVE_HIREDIS=1)
endif()
if(RABBITMQ_FOUND)
    target_compile_definitions(test_nvmsgbroker_live PRIVATE MAINSTREAM_HAVE_RABBITMQ=1)
endif()
if(MOSQUITTO_FOUND)
    target_compile_definitions(test_nvmsgbroker_live PRIVATE MAINSTREAM_HAVE_MOSQUITTO=1)
endif()
add_test(NAME nvmsgbroker_kafka_live COMMAND test_nvmsgbroker_live kafka)
add_test(NAME nvmsgbroker_kafka_local COMMAND test_nvmsgbroker_live kafka-local)
add_test(NAME nvmsgbroker_redis_live COMMAND test_nvmsgbroker_live redis)
add_test(NAME nvmsgbroker_amqp_live COMMAND test_nvmsgbroker_live amqp)
add_test(NAME nvmsgbroker_mqtt_live COMMAND test_nvmsgbroker_live mqtt)
add_test(NAME nvmsgbroker_azure_live COMMAND test_nvmsgbroker_live azure)
set_tests_properties(
    nvmsgbroker_kafka_live nvmsgbroker_kafka_local nvmsgbroker_redis_live nvmsgbroker_amqp_live nvmsgbroker_mqtt_live
    nvmsgbroker_azure_live PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP" TIMEOUT 45)

# AMQP adapter config / connection-string / signature contract; no broker needed.
add_executable(test_nvmsgbroker_amqp test_nvmsgbroker_amqp.c)
target_include_directories(test_nvmsgbroker_amqp PRIVATE ${CMAKE_SOURCE_DIR}/libs/nvmsgbroker)
target_link_libraries(test_nvmsgbroker_amqp PRIVATE nvds_msgbroker)
target_compile_options(test_nvmsgbroker_amqp PRIVATE -Wall -Wextra -Werror)
if(RABBITMQ_FOUND)
    target_compile_definitions(test_nvmsgbroker_amqp PRIVATE MAINSTREAM_HAVE_RABBITMQ=1)
endif()
add_test(NAME nvmsgbroker_amqp COMMAND test_nvmsgbroker_amqp)

# MQTT adapter config / connection-string / signature contract; no broker needed.
add_executable(test_nvmsgbroker_mqtt test_nvmsgbroker_mqtt.c)
target_include_directories(test_nvmsgbroker_mqtt PRIVATE ${CMAKE_SOURCE_DIR}/libs/nvmsgbroker)
target_link_libraries(test_nvmsgbroker_mqtt PRIVATE nvds_msgbroker)
target_compile_options(test_nvmsgbroker_mqtt PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvmsgbroker_mqtt COMMAND test_nvmsgbroker_mqtt)

# MQTT adapter behaviour through the public nvds_msgapi API. The live run starts
# user-space mosquitto brokers and SKIPs without libmosquitto or a mosquitto binary.
add_executable(test_nvmsgbroker_mqtt_api test_nvmsgbroker_mqtt_api.c)
target_link_libraries(test_nvmsgbroker_mqtt_api PRIVATE nvds_msgbroker)
target_compile_options(test_nvmsgbroker_mqtt_api PRIVATE -Wall -Wextra -Werror)
if(MOSQUITTO_FOUND)
    target_compile_definitions(test_nvmsgbroker_mqtt_api PRIVATE MAINSTREAM_HAVE_MOSQUITTO=1)
endif()
add_test(NAME nvmsgbroker_mqtt_api COMMAND test_nvmsgbroker_mqtt_api offline)
add_test(NAME nvmsgbroker_mqtt_api_live COMMAND test_nvmsgbroker_mqtt_api live)
set_tests_properties(nvmsgbroker_mqtt_api_live PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP"
                                                          TIMEOUT 120)

# Azure IoT Hub adapter contract: config, connection string, properties, signature,
# SAS token; transport against an in-process fake IoT Hub MQTT endpoint. No hub needed.
pkg_check_modules(GIO QUIET gio-2.0)
add_executable(test_nvmsgbroker_azure test_nvmsgbroker_azure.c)
target_include_directories(test_nvmsgbroker_azure PRIVATE ${CMAKE_SOURCE_DIR}/libs/nvmsgbroker)
target_link_libraries(test_nvmsgbroker_azure PRIVATE nvds_msgbroker)
target_compile_options(test_nvmsgbroker_azure PRIVATE -Wall -Wextra -Werror)
if(GIO_FOUND)
    target_compile_definitions(test_nvmsgbroker_azure PRIVATE MAINSTREAM_HAVE_GIO=1)
    # GIO write failures and clock jumps are injected at the library boundary.
    target_link_options(test_nvmsgbroker_azure PRIVATE
        -Wl,--wrap=g_output_stream_write_all,--wrap=g_get_monotonic_time,--wrap=g_get_real_time)
    target_compile_definitions(test_nvmsgbroker_live PRIVATE MAINSTREAM_HAVE_AZURE=1)
endif()
add_test(NAME nvmsgbroker_azure COMMAND test_nvmsgbroker_azure)
set_tests_properties(nvmsgbroker_azure PROPERTIES TIMEOUT 120)

# Kafka adapter contract: config / proto-cfg / partition key / signature need no
# broker; the transport part uses the in-process librdkafka mock cluster.
add_executable(test_nvmsgbroker_kafka test_nvmsgbroker_kafka.c)
target_include_directories(test_nvmsgbroker_kafka PRIVATE ${CMAKE_SOURCE_DIR}/libs/nvmsgbroker)
target_link_libraries(test_nvmsgbroker_kafka PRIVATE nvds_msgbroker)
target_compile_options(test_nvmsgbroker_kafka PRIVATE -Wall -Wextra -Werror)
if(RDKAFKA_FOUND)
    target_compile_definitions(test_nvmsgbroker_kafka PRIVATE MAINSTREAM_HAVE_RDKAFKA=1)
    target_include_directories(test_nvmsgbroker_kafka PRIVATE ${RDKAFKA_INCLUDE_DIRS})
    # System and GLib failures are injected at the library boundary.
    target_link_options(test_nvmsgbroker_kafka PRIVATE
        -Wl,--wrap=socket,--wrap=connect,--wrap=poll,--wrap=g_thread_try_new)
endif()
add_test(NAME nvmsgbroker_kafka COMMAND test_nvmsgbroker_kafka)
set_tests_properties(nvmsgbroker_kafka PROPERTIES TIMEOUT 120)

# MQTT adapter transport against an in-process MQTT 3.1.1 test peer; no broker needed.
add_executable(test_nvmsgbroker_mqtt_peer test_nvmsgbroker_mqtt_peer.c)
target_include_directories(test_nvmsgbroker_mqtt_peer PRIVATE ${CMAKE_SOURCE_DIR}/libs/nvmsgbroker)
target_link_libraries(test_nvmsgbroker_mqtt_peer PRIVATE nvds_msgbroker)
target_compile_options(test_nvmsgbroker_mqtt_peer PRIVATE -Wall -Wextra -Werror)
if(MOSQUITTO_FOUND)
    target_compile_definitions(test_nvmsgbroker_mqtt_peer PRIVATE MAINSTREAM_HAVE_MOSQUITTO=1)
    target_include_directories(test_nvmsgbroker_mqtt_peer PRIVATE ${MOSQUITTO_INCLUDE_DIRS})
    # libmosquitto failures are injected at the library boundary.
    target_link_options(test_nvmsgbroker_mqtt_peer PRIVATE
        -Wl,--wrap=mosquitto_publish,--wrap=mosquitto_subscribe)
endif()
add_test(NAME nvmsgbroker_mqtt_peer COMMAND test_nvmsgbroker_mqtt_peer)
set_tests_properties(nvmsgbroker_mqtt_peer PROPERTIES TIMEOUT 120)

# AMQP adapter transport against an in-process AMQP 0-9-1 test peer; no broker needed.
add_executable(test_nvmsgbroker_amqp_peer test_nvmsgbroker_amqp_peer.c)
target_include_directories(test_nvmsgbroker_amqp_peer PRIVATE ${CMAKE_SOURCE_DIR}/libs/nvmsgbroker)
target_link_libraries(test_nvmsgbroker_amqp_peer PRIVATE nvds_msgbroker)
target_compile_options(test_nvmsgbroker_amqp_peer PRIVATE -Wall -Wextra -Werror)
if(RABBITMQ_FOUND)
    target_compile_definitions(test_nvmsgbroker_amqp_peer PRIVATE MAINSTREAM_HAVE_RABBITMQ=1)
    target_include_directories(test_nvmsgbroker_amqp_peer PRIVATE ${RABBITMQ_INCLUDE_DIRS})
    # librabbitmq failures are injected at the library boundary.
    target_link_options(test_nvmsgbroker_amqp_peer PRIVATE
        -Wl,--wrap=amqp_basic_publish,--wrap=amqp_bytes_malloc_dup,--wrap=amqp_get_sockfd)
endif()
add_test(NAME nvmsgbroker_amqp_peer COMMAND test_nvmsgbroker_amqp_peer)
set_tests_properties(nvmsgbroker_amqp_peer PROPERTIES TIMEOUT 120)

# Redis adapter transport against an in-process RESP test peer; no redis-server needed.
add_executable(test_nvmsgbroker_redis_peer test_nvmsgbroker_redis_peer.c)
target_include_directories(test_nvmsgbroker_redis_peer PRIVATE ${CMAKE_SOURCE_DIR}/libs/nvmsgbroker)
target_link_libraries(test_nvmsgbroker_redis_peer PRIVATE nvds_msgbroker)
target_compile_options(test_nvmsgbroker_redis_peer PRIVATE -Wall -Wextra -Werror)
if(HIREDIS_FOUND)
    target_compile_definitions(test_nvmsgbroker_redis_peer PRIVATE MAINSTREAM_HAVE_HIREDIS=1)
    target_include_directories(test_nvmsgbroker_redis_peer PRIVATE ${HIREDIS_INCLUDE_DIRS})
    # hiredis failures are injected at the library boundary.
    target_link_options(test_nvmsgbroker_redis_peer PRIVATE -Wl,--wrap=redisConnectWithTimeout)
endif()
add_test(NAME nvmsgbroker_redis_peer COMMAND test_nvmsgbroker_redis_peer)
set_tests_properties(nvmsgbroker_redis_peer PROPERTIES TIMEOUT 60)
