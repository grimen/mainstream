add_executable(test_cvcuda test_cvcuda.c)
target_link_libraries(test_cvcuda PRIVATE cvcuda)
target_compile_options(test_cvcuda PRIVATE -Wall -Wextra -Werror)
add_test(NAME cvcuda COMMAND test_cvcuda)
set_tests_properties(cvcuda PROPERTIES TIMEOUT 30)

add_executable(test_cvcuda_gpu test_cvcuda_gpu.c)
target_link_libraries(test_cvcuda_gpu PRIVATE cvcuda)
target_compile_options(test_cvcuda_gpu PRIVATE -Wall -Wextra -Werror)
add_test(NAME cvcuda_gpu COMMAND test_cvcuda_gpu)
set_tests_properties(cvcuda_gpu PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_cvcuda_more test_cvcuda_more.c)
target_link_libraries(test_cvcuda_more PRIVATE cvcuda)
target_compile_options(test_cvcuda_more PRIVATE -Wall -Wextra -Werror)
add_test(NAME cvcuda_more COMMAND test_cvcuda_more)
set_tests_properties(cvcuda_more PROPERTIES TIMEOUT 60)
add_test(NAME cvcuda_more_amd COMMAND test_cvcuda_more --amd)
set_tests_properties(cvcuda_more_amd PROPERTIES TIMEOUT 120 ENVIRONMENT "HIP_VISIBLE_DEVICES=0"
                                                SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_cvcuda_faults test_cvcuda_faults.c)
target_link_libraries(test_cvcuda_faults PRIVATE cvcuda)
target_compile_options(test_cvcuda_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(test_cvcuda_faults PRIVATE -Wl,--wrap=cvcuda_hip_available
                    -Wl,--wrap=cvcuda_hip_alloc -Wl,--wrap=malloc -Wl,--wrap=calloc)
add_test(NAME cvcuda_faults COMMAND test_cvcuda_faults)
set_tests_properties(cvcuda_faults PROPERTIES TIMEOUT 60)

if(TARGET cvcuda_hip)
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(
        test_cvcuda test_cvcuda_gpu test_cvcuda_more test_cvcuda_faults
        PROPERTIES LINKER_LANGUAGE CXX HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
