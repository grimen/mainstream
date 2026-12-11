# Parity is what the suite proves. tests/parity/features.tsv maps every page of
# the official DeepStream 9.1 docs and every upstream DeepStream app to the
# CTest names that prove it; `just parity` writes the report from a run.
# parity_map fails if a doc page or app has no row, or a pattern matches no test.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME parity_report_unit
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_report.py)
set_tests_properties(parity_report_unit PROPERTIES ENVIRONMENT
                     "PARITY_BUILD=${CMAKE_BINARY_DIR};PARITY_CTEST=${CMAKE_CTEST_COMMAND}")
add_test(NAME parity_map
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/../tools/parity/report.py
                 --build ${CMAKE_BINARY_DIR} --ctest ${CMAKE_CTEST_COMMAND} --check)
