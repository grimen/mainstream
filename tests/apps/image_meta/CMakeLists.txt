# AMD acceptance. The unmodified image-meta binary is the
# deepstream_image_meta_test_host target from tests/libs/obj_encode, which
# links libnvds_batch_jpegenc. CPU CI leaves this test unregistered.
# The runner sets HIP_VISIBLE_DEVICES=0 only on the app child.
option(IMAGE_META_ENABLE_AMD "Register AMD image-meta acceptance" OFF)
if(IMAGE_META_ENABLE_AMD)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    get_filename_component(IMAGE_META_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    add_test(
        NAME image_meta_amd
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
            "$<TARGET_FILE:deepstream_image_meta_test_host>" "${CMAKE_BINARY_DIR}/gst-plugins"
            "${IMAGE_META_REPO}")
    set_tests_properties(
        image_meta_amd
        PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE LABELS hardware
                   WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
else()
    mainstream_opt_in_tests(IMAGE_META_ENABLE_AMD image_meta_amd)
endif()
