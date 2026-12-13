find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(SAVANT_COMPAT_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)

add_test(NAME savant_compat_source
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_source_contract.py" --repo
                 "${SAVANT_COMPAT_REPO}")
add_test(NAME savant_compat_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                       "${CMAKE_CURRENT_LIST_DIR}" -p test_oracle.py)
set_tests_properties(savant_compat_source savant_compat_oracle PROPERTIES TIMEOUT 30)

if(TARGET gst_helper AND TARGET nvbufsurface)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SAVANT_GENERATOR_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
    set(SAVANT_GENERATOR_SOURCE
        "${SAVANT_COMPAT_REPO}/examples/savant/libs/nvbufsurfacegenerator/nvbufsurfacegenerator")
    add_executable(test_savant_nvbufsurface_generator
                   test_nvbufsurface_generator.cpp
                   "${SAVANT_GENERATOR_SOURCE}/src/nvbufsurface_generator.cpp")
    target_include_directories(test_savant_nvbufsurface_generator
                               PRIVATE "${SAVANT_COMPAT_REPO}/includes"
                                       "${SAVANT_GENERATOR_SOURCE}/include")
    target_link_libraries(test_savant_nvbufsurface_generator
                          PRIVATE PkgConfig::SAVANT_GENERATOR_GST gst_helper bufferpool nvbufsurface
                                  nvdsgst_meta nvds_meta)
    target_compile_features(test_savant_nvbufsurface_generator PRIVATE cxx_std_17)
    add_test(NAME savant_nvbufsurface_generator COMMAND test_savant_nvbufsurface_generator)
    set_tests_properties(savant_nvbufsurface_generator PROPERTIES TIMEOUT 30)
endif()

option(SAVANT_COMPAT_ENABLE_AMD "Register Savant AMD acceptance" OFF)
if(SAVANT_COMPAT_ENABLE_AMD)
    if(NOT TARGET nvdsgst_meta OR NOT TARGET ms_cudart)
        message(FATAL_ERROR "SAVANT_COMPAT_ENABLE_AMD requires the mainstream src build with ms_cudart")
    endif()
    find_package(Python3 REQUIRED COMPONENTS Interpreter Development.Module)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SAVANT_COMPAT_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" -c "import sysconfig; print(sysconfig.get_path('purelib'))"
        OUTPUT_VARIABLE SAVANT_COMPAT_PURELIB
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" -c "import savant_rs; print(savant_rs.__path__[0])"
        OUTPUT_VARIABLE SAVANT_COMPAT_SAVANT_RS
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE SAVANT_COMPAT_SAVANT_RS_RESULT)
    if(NOT SAVANT_COMPAT_SAVANT_RS_RESULT EQUAL 0)
        message(FATAL_ERROR "Savant acceptance requires the pinned savant-rs package")
    endif()
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" -m pybind11 --cmakedir
        OUTPUT_VARIABLE SAVANT_COMPAT_PYBIND11_DIR
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE SAVANT_COMPAT_PYBIND11_RESULT)
    if(NOT SAVANT_COMPAT_PYBIND11_RESULT EQUAL 0)
        message(FATAL_ERROR "Savant acceptance requires pybind11")
    endif()
    find_package(pybind11 CONFIG REQUIRED PATHS "${SAVANT_COMPAT_PYBIND11_DIR}" NO_DEFAULT_PATH)

    set(SAVANT_COMPAT_SAVANT_META
        "${SAVANT_COMPAT_REPO}/examples/savant/libs/gstsavantframemeta/gstsavantframemeta")
    set(SAVANT_COMPAT_SAVANT_PYMETA
        "${SAVANT_COMPAT_REPO}/examples/savant/libs/gstsavantframemeta/pygstsavantframemeta")
    file(GLOB SAVANT_COMPAT_SAVANT_CORE "${SAVANT_COMPAT_SAVANT_RS}.libs/libsavant_core-*.so")
    file(GLOB SAVANT_COMPAT_SAVANT_CORE_PY "${SAVANT_COMPAT_SAVANT_RS}.libs/libsavant_core_py-*.so")
    file(GLOB SAVANT_COMPAT_SAVANT_RS_LIB "${SAVANT_COMPAT_SAVANT_RS}/savant_rs.cpython*.so")
    add_library(savant_compat_savant_core SHARED IMPORTED)
    set_target_properties(savant_compat_savant_core PROPERTIES IMPORTED_LOCATION
                                                          "${SAVANT_COMPAT_SAVANT_CORE}")
    add_library(savant_compat_savant_core_py SHARED IMPORTED)
    set_target_properties(savant_compat_savant_core_py PROPERTIES IMPORTED_LOCATION
                                                             "${SAVANT_COMPAT_SAVANT_CORE_PY}")
    add_library(savant_compat_savant_rs SHARED IMPORTED)
    set_target_properties(savant_compat_savant_rs PROPERTIES IMPORTED_LOCATION
                                                        "${SAVANT_COMPAT_SAVANT_RS_LIB}")

    add_library(
        savant_compat_gstsavantframemeta SHARED
        "${SAVANT_COMPAT_SAVANT_META}/src/gstsavantframemeta.cpp"
        "${SAVANT_COMPAT_SAVANT_META}/src/gstsavantbatchmeta.cpp"
        "${SAVANT_COMPAT_SAVANT_META}/src/nvdssavantframemeta.cpp"
        "${SAVANT_COMPAT_SAVANT_META}/src/savantrsprobes.cpp"
        "${SAVANT_COMPAT_SAVANT_META}/src/savantnvprobes.cpp")
    target_compile_definitions(savant_compat_gstsavantframemeta PRIVATE SAVANT_NVDS_ENABLED=1)
    target_include_directories(
        savant_compat_gstsavantframemeta
        PUBLIC "${SAVANT_COMPAT_SAVANT_META}/include"
        PRIVATE "${SAVANT_COMPAT_REPO}/includes" "${SAVANT_COMPAT_SAVANT_RS}/include")
    target_link_libraries(
        savant_compat_gstsavantframemeta
        PRIVATE PkgConfig::SAVANT_COMPAT_GST nvdsgst_meta nvds_meta savant_compat_savant_core
                savant_compat_savant_core_py savant_compat_savant_rs)
    set_target_properties(
        savant_compat_gstsavantframemeta
        PROPERTIES OUTPUT_NAME gstsavantframemeta
                   LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/savant"
                   BUILD_RPATH "${SAVANT_COMPAT_SAVANT_RS};${SAVANT_COMPAT_SAVANT_RS}.libs")

    file(GLOB SAVANT_COMPAT_SAVANT_PY_SOURCES "${SAVANT_COMPAT_SAVANT_PYMETA}/*.cpp")
    pybind11_add_module(savant_compat_pygstsavantframemeta ${SAVANT_COMPAT_SAVANT_PY_SOURCES})
    target_compile_definitions(savant_compat_pygstsavantframemeta PRIVATE SAVANT_NVDS_ENABLED=1)
    target_include_directories(
        savant_compat_pygstsavantframemeta
        PRIVATE "${SAVANT_COMPAT_REPO}/includes" "${SAVANT_COMPAT_SAVANT_RS}/include"
                "${SAVANT_COMPAT_SAVANT_META}/include" "${SAVANT_COMPAT_SAVANT_PYMETA}")
    target_link_libraries(savant_compat_pygstsavantframemeta PRIVATE savant_compat_gstsavantframemeta
                                                                PkgConfig::SAVANT_COMPAT_GST)
    set_target_properties(
        savant_compat_pygstsavantframemeta
        PROPERTIES OUTPUT_NAME pygstsavantframemeta
                   LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/savant/pygstsavantframemeta"
                   BUILD_RPATH "${SAVANT_COMPAT_SAVANT_RS};${SAVANT_COMPAT_SAVANT_RS}.libs")
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/savant/pygstsavantframemeta")
    file(COPY "${SAVANT_COMPAT_SAVANT_PYMETA}/__init__.py"
         DESTINATION "${CMAKE_BINARY_DIR}/savant/pygstsavantframemeta")

    if(NOT TARGET pysavantboost)
        message(FATAL_ERROR "SAVANT_COMPAT_ENABLE_AMD requires the portable pysavantboost binding")
    endif()
    add_test(NAME savant_compat_pysavantboost
             COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_LIST_DIR}" -p
                     test_pysavantboost.py)
    set_tests_properties(
        savant_compat_pysavantboost
        PROPERTIES
            TIMEOUT
            30
            ENVIRONMENT
            "PYTHONPATH=${SAVANT_COMPAT_PURELIB}:${SAVANT_COMPAT_REPO}/src/bindings:${CMAKE_BINARY_DIR}/savant"
    )
    add_test(NAME savant_compat_savant_compat
             COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_LIST_DIR}" -p
                     test_savant_compat.py)
    set_tests_properties(
        savant_compat_savant_compat
        PROPERTIES TIMEOUT 30 ENVIRONMENT
                   "PYTHONPATH=${SAVANT_COMPAT_PURELIB}:${SAVANT_COMPAT_REPO}/examples/savant")
    add_test(NAME savant_compat_opencv COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                           "${CMAKE_CURRENT_LIST_DIR}" -p test_opencv.py)
    # CuPy and torch must share torch's bundled HIP: setup_savant.sh aliases it
    # in <checkout>/build/rocm-runtime. The host ROCm in front of it makes torch
    # report no HIP GPU.
    set_tests_properties(
        savant_compat_opencv
        PROPERTIES
            TIMEOUT
            60
            ENVIRONMENT
            "PYTHONPATH=${SAVANT_COMPAT_PURELIB}:${SAVANT_COMPAT_REPO}/src/bindings:${CMAKE_BINARY_DIR}/savant;LD_LIBRARY_PATH=${SAVANT_COMPAT_REPO}/build/rocm-runtime:/opt/rocm/lib"
    )
    add_custom_target(
        savant_compat_apps
        DEPENDS savant_compat_pygstsavantframemeta
                pysavantboost
                pynvbufsurfacegenerator
                pyds_shim
                nvdsgst_helper
                gstnvmultistream
                gstnvvideoconvert
                gstnvv4l2enc
                gstnvv4l2dec
                gstnvinfer
                gstnvtracker
                gstnvdsosd
                gstnvdspreprocess
                gstnvdspostprocess
                gstnvdewarper
                gstnvsegvisual
                gstnvimage
                gstnvdsanalytics
                gstnvmultistreamtiler
                gstnvdsmetautils
                gstnvdsvideotemplate
                gstnvvideoencfilesinkbin)

    file(READ "${SAVANT_COMPAT_REPO}/tests/fixtures/savant_compat/catalog.json" SAVANT_COMPAT_CATALOG)
    string(JSON SAVANT_COMPAT_COUNT LENGTH "${SAVANT_COMPAT_CATALOG}" variants)
    math(EXPR SAVANT_COMPAT_LAST "${SAVANT_COMPAT_COUNT} - 1")
    foreach(index RANGE ${SAVANT_COMPAT_LAST})
        string(JSON variant MEMBER "${SAVANT_COMPAT_CATALOG}" variants ${index})
        string(
            JSON
            blocker
            ERROR_VARIABLE
            no_blocker
            GET
            "${SAVANT_COMPAT_CATALOG}"
            variants
            ${variant}
            unsupported)
        if(blocker)
            message(STATUS "Savant app ${variant} unsupported: ${blocker}")
            continue()
        endif()
        add_test(NAME savant_compat_${variant}
                 COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py"
                         --variant "${variant}" --build "${CMAKE_BINARY_DIR}")
        set_tests_properties(savant_compat_${variant} PROPERTIES TIMEOUT 3600 RUN_SERIAL TRUE LABELS
                                                             hardware)
    endforeach()
else()
    file(READ "${SAVANT_COMPAT_REPO}/tests/fixtures/savant_compat/catalog.json" SAVANT_COMPAT_CATALOG)
    string(JSON SAVANT_COMPAT_COUNT LENGTH "${SAVANT_COMPAT_CATALOG}" variants)
    math(EXPR SAVANT_COMPAT_LAST "${SAVANT_COMPAT_COUNT} - 1")
    foreach(index RANGE ${SAVANT_COMPAT_LAST})
        string(JSON variant MEMBER "${SAVANT_COMPAT_CATALOG}" variants ${index})
        string(JSON blocker ERROR_VARIABLE no_blocker GET "${SAVANT_COMPAT_CATALOG}" variants
               ${variant} unsupported)
        if(NOT blocker)
            mainstream_opt_in_tests(SAVANT_COMPAT_ENABLE_AMD savant_compat_${variant})
        endif()
    endforeach()
endif()
