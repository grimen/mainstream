# Issue #470 AMD acceptance. The unmodified image-meta binary is the
# deepstream_image_meta_test_host target from tests/libs/obj_encode, which
# links libnvds_batch_jpegenc. CPU CI leaves this test unregistered.
# The runner sets HIP_VISIBLE_DEVICES=0 only on the app child.
option(ISSUE_470_ENABLE_AMD "Register issue 470 AMD image-meta acceptance" OFF)
if(ISSUE_470_ENABLE_AMD)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    get_filename_component(ISSUE470_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    add_test(
        NAME issue_470_amd
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
            "$<TARGET_FILE:deepstream_image_meta_test_host>" "${CMAKE_BINARY_DIR}/gst-plugins"
            "${ISSUE470_REPO}")
    set_tests_properties(
        issue_470_amd
        PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE LABELS hardware
                   WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
