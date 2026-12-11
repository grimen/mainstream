add_executable(test_nvdsnmos test_nvdsnmos.c)
target_link_libraries(test_nvdsnmos PRIVATE nvdsnmos)
target_compile_options(test_nvdsnmos PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsnmos COMMAND test_nvdsnmos)
set_tests_properties(nvdsnmos PROPERTIES TIMEOUT 30)

# IS-05 Connection API + IS-04 shape/activation contract (loopback only)
add_executable(test_nvdsnmos_is05 test_nvdsnmos_is05.c)
target_link_libraries(test_nvdsnmos_is05 PRIVATE nvdsnmos)
target_compile_options(test_nvdsnmos_is05 PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsnmos_is05 COMMAND test_nvdsnmos_is05)
set_tests_properties(nvdsnmos_is05 PROPERTIES TIMEOUT 60)

# G8–G11. The test publishes a registry over Avahi; the node has no registry
# address on the frozen header and must discover this service itself.
find_package(PkgConfig REQUIRED)
pkg_check_modules(AVAHI_CLIENT avahi-client)
if(AVAHI_CLIENT_FOUND)
  add_executable(test_nvdsnmos_discovery test_nvdsnmos_discovery.c)
  target_include_directories(test_nvdsnmos_discovery PRIVATE ${AVAHI_CLIENT_INCLUDE_DIRS})
  target_link_libraries(test_nvdsnmos_discovery PRIVATE nvdsnmos ${AVAHI_CLIENT_LIBRARIES})
  target_compile_options(test_nvdsnmos_discovery PRIVATE -Wall -Wextra -Werror)
  add_test(NAME nvdsnmos_discovery COMMAND test_nvdsnmos_discovery)
  set_tests_properties(nvdsnmos_discovery PROPERTIES TIMEOUT 30)

  # mDNS DNS-SD against a stand-in Avahi daemon: the executable defines the
  # avahi-client entry points the library calls; no daemon is needed.
  add_executable(test_nvdsnmos_avahi test_nvdsnmos_avahi.c)
  target_include_directories(test_nvdsnmos_avahi PRIVATE ${AVAHI_CLIENT_INCLUDE_DIRS})
  target_link_libraries(test_nvdsnmos_avahi PRIVATE nvdsnmos ${AVAHI_CLIENT_LIBRARIES})
  target_compile_options(test_nvdsnmos_avahi PRIVATE -Wall -Wextra -Werror)
  add_test(NAME nvdsnmos_avahi COMMAND test_nvdsnmos_avahi)
  set_tests_properties(nvdsnmos_avahi PROPERTIES TIMEOUT 60)
endif()

# IS-04 registration, heartbeats, IS-09 and the deprecated /target. The
# executable answers the library's unicast DNS-SD (res_search/res_query)
# itself; registry, System API and manifest host are a loopback HTTP server.
add_executable(test_nvdsnmos_registration test_nvdsnmos_registration.c)
target_link_libraries(test_nvdsnmos_registration PRIVATE nvdsnmos)
target_compile_options(test_nvdsnmos_registration PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsnmos_registration COMMAND test_nvdsnmos_registration)
set_tests_properties(nvdsnmos_registration PROPERTIES TIMEOUT 150)

# Configuration, logging, IS-04 shapes, IS-05 validation, HTTP robustness.
add_executable(test_nvdsnmos_api test_nvdsnmos_api.c)
target_link_libraries(test_nvdsnmos_api PRIVATE nvdsnmos)
target_compile_options(test_nvdsnmos_api PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsnmos_api COMMAND test_nvdsnmos_api)
set_tests_properties(nvdsnmos_api PROPERTIES TIMEOUT 60)

# Failing system and library calls: the static library's calls go through
# -Wl,--wrap stand-ins that fail on request (allocation, sockets, threads,
# clocks, EINTR). Registry and DNS-SD are in process, loopback only.
set(NVDSNMOS_FAULT_WRAPS malloc calloc realloc fopen fread clock_gettime gethostname socket
    getsockname pthread_create poll accept recv send getaddrinfo)
list(TRANSFORM NVDSNMOS_FAULT_WRAPS PREPEND "-Wl,--wrap=" OUTPUT_VARIABLE NVDSNMOS_FAULT_LINK)
add_executable(test_nvdsnmos_faults test_nvdsnmos_faults.c)
target_link_libraries(test_nvdsnmos_faults PRIVATE nvdsnmos)
target_link_options(test_nvdsnmos_faults PRIVATE ${NVDSNMOS_FAULT_LINK})
target_compile_options(test_nvdsnmos_faults PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsnmos_faults COMMAND test_nvdsnmos_faults)
set_tests_properties(nvdsnmos_faults PROPERTIES TIMEOUT 120)
