add_executable(test_nvmsgconv test_nvmsgconv.c)
target_link_libraries(test_nvmsgconv PRIVATE nvds_msgconv)
target_compile_options(test_nvmsgconv PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvmsgconv COMMAND test_nvmsgconv ${CMAKE_CURRENT_SOURCE_DIR}/msgconv_schema_config.txt)

# DeepStream full-schema contract: C driver feeds fixed metas, Python checks
# the JSON (key names / types / values) against the upstream schema.
add_executable(nvmsgconv_schema_dump nvmsgconv_schema_dump.c)
target_link_libraries(nvmsgconv_schema_dump PRIVATE nvds_msgconv)
target_compile_options(nvmsgconv_schema_dump PRIVATE -Wall -Wextra -Werror)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME nvmsgconv_schema
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_nvmsgconv_schema.py
                 $<TARGET_FILE:nvmsgconv_schema_dump>
                 ${CMAKE_CURRENT_SOURCE_DIR}/msgconv_schema_config.txt)

# Same contract, YAML config (DS nvmsgconv accepts .yml / .yaml configs; the
# deepstream-test4 YAML app mode passes dstest4_msgconv_config.yml).
add_test(NAME nvmsgconv_yaml COMMAND test_nvmsgconv ${CMAKE_CURRENT_SOURCE_DIR}/msgconv_schema_config.yml)
add_test(NAME nvmsgconv_schema_yaml
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_nvmsgconv_schema.py
                 $<TARGET_FILE:nvmsgconv_schema_dump>
                 ${CMAKE_CURRENT_SOURCE_DIR}/msgconv_schema_config.yml)
