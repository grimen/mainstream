find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME issue_894_kvs_local COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                          "${CMAKE_CURRENT_LIST_DIR}" -p test_kvs_local.py)
set_tests_properties(issue_894_kvs_local PROPERTIES TIMEOUT 30)

if(DEFINED ENV{KVS_SDK_BASE_DIR} AND EXISTS "$ENV{KVS_SDK_BASE_DIR}/src/KinesisVideoStream.h")
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(ISSUE894_LOG4CPLUS REQUIRED IMPORTED_TARGET log4cplus)
    add_executable(
        issue894_frame_buffer
        test_frame_buffer.cpp
        "${CMAKE_CURRENT_LIST_DIR}/../../../examples/savant/libs/pykvssdk/pykvssdk/frame_buffer.cpp"
    )
    set(ISSUE894_PIC
        "$ENV{KVS_SDK_BASE_DIR}/dependency/libkvscproducer/kvscproducer-src/dependency/libkvspic/kvspic-src"
    )
    target_include_directories(
        issue894_frame_buffer
        PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../../examples/savant/libs/pykvssdk/pykvssdk"
                "$ENV{KVS_SDK_BASE_DIR}/src"
                "$ENV{KVS_SDK_BASE_DIR}/dependency/libkvscproducer/kvscproducer-src/src/include"
                "${ISSUE894_LOG4CPLUS_PREFIX}/include"
                "$ENV{KVS_DEPS_DIR}/usr/include")
    file(
        GLOB ISSUE894_PIC_COMPONENTS
        LIST_DIRECTORIES true
        "${ISSUE894_PIC}/src/*")
    foreach(component IN LISTS ISSUE894_PIC_COMPONENTS)
        if(IS_DIRECTORY "${component}/include")
            target_include_directories(issue894_frame_buffer PRIVATE "${component}/include")
        endif()
    endforeach()
    target_link_directories(issue894_frame_buffer PRIVATE "$ENV{KVS_DEPS_DIR}/usr/lib")
    target_link_libraries(issue894_frame_buffer PRIVATE PkgConfig::ISSUE894_LOG4CPLUS)
    add_test(NAME issue_894_frame_buffer COMMAND issue894_frame_buffer)
endif()
