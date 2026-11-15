find_package(Python3 COMPONENTS Interpreter Development.Module QUIET)
if(NOT Python3_Interpreter_FOUND OR NOT Python3_Development.Module_FOUND)
    return()
endif()
execute_process(
    COMMAND "${Python3_EXECUTABLE}" -m pybind11 --cmakedir
    OUTPUT_VARIABLE PYNVBUFSURFACE_PYBIND11_DIR
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
    RESULT_VARIABLE PYNVBUFSURFACE_PYBIND11_RESULT)
if(NOT PYNVBUFSURFACE_PYBIND11_RESULT EQUAL 0)
    return()
endif()
find_package(pybind11 CONFIG QUIET PATHS "${PYNVBUFSURFACE_PYBIND11_DIR}" NO_DEFAULT_PATH)
if(NOT pybind11_FOUND)
    return()
endif()

get_filename_component(PYNVBUFSURFACE_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(PYNVBUFSURFACE_SOURCE "${PYNVBUFSURFACE_REPO}/examples/savant/libs/nvbufsurfacegenerator")
if(NOT EXISTS "${PYNVBUFSURFACE_SOURCE}/nvbufsurfacegenerator/src/nvbufsurface_generator.cpp")
    return()
endif()
find_package(PkgConfig REQUIRED)
pkg_check_modules(PYNVBUFSURFACE_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
set_property(TARGET gst_helper bufferpool nvbufsurface nvdsgst_meta nvds_meta
             PROPERTY POSITION_INDEPENDENT_CODE ON)
pybind11_add_module(
    pynvbufsurfacegenerator MODULE
    "${PYNVBUFSURFACE_SOURCE}/nvbufsurfacegenerator/src/nvbufsurface_generator.cpp"
    "${PYNVBUFSURFACE_SOURCE}/pynvbufsurfacegenerator/pygstsavantframemeta.cpp")
target_include_directories(
    pynvbufsurfacegenerator
    PRIVATE "${PYNVBUFSURFACE_REPO}/includes"
            "${PYNVBUFSURFACE_SOURCE}/nvbufsurfacegenerator/include"
            "${PYNVBUFSURFACE_SOURCE}/pynvbufsurfacegenerator")
target_link_libraries(
    pynvbufsurfacegenerator
    PRIVATE PkgConfig::PYNVBUFSURFACE_GST gst_helper bufferpool nvbufsurface nvdsgst_meta nvds_meta)
target_compile_features(pynvbufsurfacegenerator PRIVATE cxx_std_17)
set_target_properties(pynvbufsurfacegenerator PROPERTIES LIBRARY_OUTPUT_DIRECTORY
    "${CMAKE_BINARY_DIR}/savant/pynvbufsurfacegenerator")
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/savant/pynvbufsurfacegenerator")
file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/python/__init__.py"
     DESTINATION "${CMAKE_BINARY_DIR}/savant/pynvbufsurfacegenerator")
