# Fetch script is tracked; large ONNX weights are gitignored and must not
# fail cpu-ci when absent. This only checks the script exists and runs.
get_filename_component(REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
add_test(NAME fetch_models_script COMMAND "${REPO_ROOT}/scripts/fetch-models.sh" --help)
set_tests_properties(fetch_models_script PROPERTIES
    PASS_REGULAR_EXPRESSION "fetch-models")
