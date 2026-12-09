find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME kvs_local_kvs_local COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                          "${CMAKE_CURRENT_LIST_DIR}" -p test_kvs_local.py)
set_tests_properties(kvs_local_kvs_local PROPERTIES TIMEOUT 30)

if(DEFINED ENV{KVS_SDK_BASE_DIR} AND EXISTS "$ENV{KVS_SDK_BASE_DIR}/src/KinesisVideoStream.h")
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(KVS_LOCAL_LOG4CPLUS REQUIRED IMPORTED_TARGET log4cplus)
    add_executable(
        kvs_local_frame_buffer
        test_frame_buffer.cpp
        "${CMAKE_CURRENT_LIST_DIR}/../../../examples/savant/libs/pykvssdk/pykvssdk/frame_buffer.cpp"
    )
    set(KVS_LOCAL_PIC
        "$ENV{KVS_SDK_BASE_DIR}/dependency/libkvscproducer/kvscproducer-src/dependency/libkvspic/kvspic-src"
    )
    target_include_directories(
        kvs_local_frame_buffer
        PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../../examples/savant/libs/pykvssdk/pykvssdk"
                "$ENV{KVS_SDK_BASE_DIR}/src"
                "$ENV{KVS_SDK_BASE_DIR}/dependency/libkvscproducer/kvscproducer-src/src/include"
                "${KVS_LOCAL_LOG4CPLUS_PREFIX}/include"
                "$ENV{KVS_DEPS_DIR}/usr/include")
    file(
        GLOB KVS_LOCAL_PIC_COMPONENTS
        LIST_DIRECTORIES true
        "${KVS_LOCAL_PIC}/src/*")
    foreach(component IN LISTS KVS_LOCAL_PIC_COMPONENTS)
        if(IS_DIRECTORY "${component}/include")
            target_include_directories(kvs_local_frame_buffer PRIVATE "${component}/include")
        endif()
    endforeach()
    target_link_directories(kvs_local_frame_buffer PRIVATE "$ENV{KVS_DEPS_DIR}/usr/lib")
    target_link_libraries(kvs_local_frame_buffer PRIVATE PkgConfig::KVS_LOCAL_LOG4CPLUS)
    add_test(NAME kvs_local_frame_buffer COMMAND kvs_local_frame_buffer)
endif()
