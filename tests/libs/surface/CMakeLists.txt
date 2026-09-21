add_executable(test_nvbufsurface test_nvbufsurface.c)
target_include_directories(test_nvbufsurface PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes)
target_link_libraries(test_nvbufsurface PRIVATE nvbufsurface)
target_compile_options(test_nvbufsurface PRIVATE -Wall -Wextra -Werror)

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(TEST_EGL QUIET egl)
    pkg_check_modules(TEST_GBM QUIET gbm)
endif()
if(TEST_EGL_FOUND AND TEST_GBM_FOUND)
    target_compile_definitions(test_nvbufsurface PRIVATE HAVE_EGL=1 HAVE_GBM=1)
    target_include_directories(test_nvbufsurface PRIVATE ${TEST_EGL_INCLUDE_DIRS}
                                                         ${TEST_GBM_INCLUDE_DIRS})
    target_link_directories(test_nvbufsurface PRIVATE ${TEST_EGL_LIBRARY_DIRS}
                          ${TEST_GBM_LIBRARY_DIRS})
    target_link_libraries(test_nvbufsurface PRIVATE ${TEST_EGL_LIBRARIES} ${TEST_GBM_LIBRARIES})
endif()

add_test(NAME nvbufsurface COMMAND test_nvbufsurface)
