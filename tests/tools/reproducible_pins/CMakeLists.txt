# The acceptance manifests pin the SHA-256 of these built artifacts:
#   nvds_masktracker               tests/fixtures/masktracker/manifest.json
#   nvds_nvdcf                     tests/fixtures/tracker_3d/manifest.json
#   servicemaker_action_3d_cpp_app tests/fixtures/servicemaker_action_3d/manifest.json
#   triton_ensemble_triton_backend tests/fixtures/triton_ensemble/manifest.json
#   triton_ensemble_processor      tests/fixtures/triton_ensemble/manifest.json
#   ipc_super_resolution_ipc_app   tests/fixtures/ipc_super_resolution/manifest.json
#   ipc_super_resolution_sr_custom tests/fixtures/ipc_super_resolution/manifest.json
#   gstnvunixfd                    tests/fixtures/ipc_super_resolution/manifest.json
# The check builds them from two checkout paths into two build paths and
# requires equal bytes. It builds outside this tree, in TMPDIR.
set(_repro_specs "")
foreach(_target IN ITEMS nvds_masktracker nvds_nvdcf servicemaker_action_3d_cpp_app
                         triton_ensemble_triton_backend triton_ensemble_processor
                         ipc_super_resolution_ipc_app ipc_super_resolution_sr_custom)
    if(TARGET ${_target})
        list(APPEND _repro_specs "${_target}=$<TARGET_FILE:${_target}>")
    endif()
endforeach()
# gstnvunixfd is pinned only where the IPC acceptance registers it.
if(TARGET ipc_super_resolution_ipc_app)
    list(APPEND _repro_specs "gstnvunixfd=$<TARGET_FILE:gstnvunixfd>")
endif()
set(_repro_args "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}\n")
# The options that register the pinned targets.
foreach(_option IN ITEMS MASKTRACKER_ENABLE_AMD TRACKER_3D_ENABLE_AMD IPC_SUPER_RESOLUTION_ENABLE_AMD)
    if(${_option})
        string(APPEND _repro_args "-D${_option}=ON\n")
    endif()
endforeach()
foreach(_var IN ITEMS CMAKE_C_COMPILER CMAKE_CXX_COMPILER CMAKE_HIP_COMPILER CMAKE_HIP_ARCHITECTURES)
    if(${_var})
        string(APPEND _repro_args "-D${_var}=${${_var}}\n")
    endif()
endforeach()
# One configure argument per line; a HIP architecture list keeps its ';'.
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/configure_args.txt" "${_repro_args}")
get_filename_component(_repro_repo "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
add_test(NAME reproducible_pinned_artifacts
         COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/check_reproducible.sh" "${_repro_repo}"
                 "${CMAKE_BINARY_DIR}" ${_repro_specs})
set_tests_properties(
    reproducible_pinned_artifacts
    PROPERTIES TIMEOUT 1800 RUN_SERIAL TRUE
               ENVIRONMENT
               "REPRO_CMAKE=${CMAKE_COMMAND};REPRO_CMAKE_ARGS_FILE=${CMAKE_CURRENT_BINARY_DIR}/configure_args.txt")
