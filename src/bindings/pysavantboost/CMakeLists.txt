find_package(Python3 COMPONENTS Interpreter Development.Module QUIET)
if(NOT Python3_Interpreter_FOUND OR NOT Python3_Development.Module_FOUND)
    return()
endif()
execute_process(
    COMMAND "${Python3_EXECUTABLE}" -m pybind11 --cmakedir
    OUTPUT_VARIABLE PYSAVANTBOOST_PYBIND11_DIR
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
    RESULT_VARIABLE PYSAVANTBOOST_PYBIND11_RESULT)
if(NOT PYSAVANTBOOST_PYBIND11_RESULT EQUAL 0)
    message(STATUS "pysavantboost: pybind11 not available")
    return()
endif()
find_package(pybind11 CONFIG QUIET PATHS "${PYSAVANTBOOST_PYBIND11_DIR}" NO_DEFAULT_PATH)
if(NOT pybind11_FOUND)
    return()
endif()

get_filename_component(PYSAVANTBOOST_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(PYSAVANTBOOST_SAVANT "${PYSAVANTBOOST_REPO}/examples/savant/libs/savantboost")
if(NOT EXISTS "${PYSAVANTBOOST_SAVANT}/pysavantboost/src/b_rbbox_meta.cpp")
    message(STATUS "pysavantboost: initialize examples/savant to build the binding")
    return()
endif()
find_package(PkgConfig REQUIRED)
pkg_check_modules(PYSAVANTBOOST_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

pybind11_add_module(
    pysavantboost MODULE
    pysavantboost.cpp
    "${PYSAVANTBOOST_SAVANT}/pysavantboost/src/b_rbbox_meta.cpp"
    "${PYSAVANTBOOST_SAVANT}/savantboost/deepstream/dsrbbox_meta.cpp")
target_include_directories(
    pysavantboost
    PRIVATE "${PYSAVANTBOOST_REPO}/includes"
            "${PYSAVANTBOOST_SAVANT}"
            "${PYSAVANTBOOST_SAVANT}/pysavantboost/include"
            "${PYSAVANTBOOST_SAVANT}/savantboost")
target_link_libraries(pysavantboost PRIVATE nvds_meta PkgConfig::PYSAVANTBOOST_GST)
target_compile_features(pysavantboost PRIVATE cxx_std_17)
set_target_properties(pysavantboost PROPERTIES OUTPUT_NAME _pysavantboost LIBRARY_OUTPUT_DIRECTORY
                                                 "${CMAKE_BINARY_DIR}/savant")
