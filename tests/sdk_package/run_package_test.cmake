# prism_sdk_package_test: installs the build into WORK/install, a prefix other than the configured one,
# then configures, builds and runs tests/sdk_package against it through find_package(Prism CONFIG).
#   cmake -DBUILD_DIR= -DCONFIG= -DSOURCE= -DWORK= -DGENERATOR= [-DPLATFORM=] [-DTOOLSET=]
#         [-DDEPENDENCY_PREFIXES=<;-list>] [-DPACKAGE_DIRS=<;-list of Name=dir>]
#         [-DPYTHON=<python>] [-DPYTHON_ROOT=<dir>]
#         [-DRENDER_SCENE= -DRENDER_CAMERA= -DRENDER_SIZE= -DRENDER_SPP= -DRENDER_OUTPUT=] -P <this>
# DEPENDENCY_PREFIXES and PACKAGE_DIRS locate the packages the components find (OpenUSD, MaterialX,
# OpenImageIO), as the build found them.
file(REMOVE_RECURSE "${WORK}")
set(_install "${WORK}/install")
execute_process(COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --config "${CONFIG}" --prefix "${_install}"
                RESULT_VARIABLE _result OUTPUT_QUIET)
if(_result)
    message(FATAL_ERROR "installing the build failed: ${_result}")
endif()
foreach(_file PrismConfig.cmake PrismConfigVersion.cmake PrismTargets.cmake)
    file(GLOB_RECURSE _found "${_install}/*/${_file}")
    if(NOT _found)
        message(FATAL_ERROR "the install has no ${_file}")
    endif()
endforeach()

set(_generator -G "${GENERATOR}")
if(PLATFORM)
    list(APPEND _generator -A "${PLATFORM}")
endif()
if(TOOLSET)
    list(APPEND _generator -T "${TOOLSET}")
endif()
set(_prefix_path "${_install}" ${DEPENDENCY_PREFIXES})
set(_package_dirs "")
foreach(_entry IN LISTS PACKAGE_DIRS)
    if(_entry MATCHES "^([A-Za-z0-9_]+)=(.+)$")
        list(APPEND _package_dirs "-D${CMAKE_MATCH_1}_DIR=${CMAKE_MATCH_2}")
    endif()
endforeach()
# The usd component finds OpenUSD, which needs the Python it was built with (PYTHON and PYTHON_ROOT,
# when given).
set(_python "")
if(PYTHON)
    list(APPEND _python "-DPython3_EXECUTABLE=${PYTHON}")
endif()
if(PYTHON_ROOT)
    list(APPEND _python "-DPython3_ROOT_DIR=${PYTHON_ROOT}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -S "${SOURCE}" -B "${WORK}/build" ${_generator}
                        "-DCMAKE_PREFIX_PATH=${_prefix_path}" ${_package_dirs}
                        "-DCMAKE_BUILD_TYPE=${CONFIG}" ${_python}
                RESULT_VARIABLE _result)
if(_result)
    message(FATAL_ERROR "configuring the package consumer failed: ${_result}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${WORK}/build" --config "${CONFIG}" RESULT_VARIABLE _result)
if(_result)
    message(FATAL_ERROR "building the package consumer failed: ${_result}")
endif()

# The prefixes the install records, for the check on where the packages resolve.
file(GLOB_RECURSE _config "${_install}/*/PrismConfig.cmake")
list(GET _config 0 _config)
file(STRINGS "${_config}" _prefix_lines REGEX "_prism_pinned_prefixes \"")
set(_build_prefixes "")
foreach(_line IN LISTS _prefix_lines)
    if(_line MATCHES "\"([^\"]+)\"")
        list(APPEND _build_prefixes "${CMAKE_MATCH_1}")
    endif()
endforeach()
if(NOT _build_prefixes)
    message(FATAL_ERROR "the installed PrismConfig.cmake records no prefixes")
endif()

# The package holds the components' packages to the build's: with no prefix or <Package>_DIR for them it
# defaults to the build's, and another <Package>_DIR is an error naming both.
file(WRITE "${WORK}/pinned/CMakeLists.txt"
"cmake_minimum_required(VERSION 3.20)
project(PrismPinnedDependencies LANGUAGES CXX)
find_package(Prism CONFIG REQUIRED COMPONENTS usd io gltf obj)
include(\"${CMAKE_CURRENT_LIST_DIR}/pinned_check.cmake\")
")
execute_process(COMMAND "${CMAKE_COMMAND}" -S "${WORK}/pinned" -B "${WORK}/pinned/default" ${_generator}
                        "-DCMAKE_PREFIX_PATH=${_install}" "-DPRISM_TEST_PREFIXES=${_build_prefixes}"
                RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _output)
if(_result)
    message(FATAL_ERROR "find_package(Prism COMPONENTS usd io gltf obj) with the install alone failed: ${_output}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -S "${WORK}/pinned" -B "${WORK}/pinned/other" ${_generator}
                        "-DCMAKE_PREFIX_PATH=${_install}" "-Dpxr_DIR=${WORK}"
                RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _output)
# CMake wraps the message.
string(REGEX REPLACE "[ \n]+" " " _output "${_output}")
if(_result EQUAL 0 OR NOT _output MATCHES "pxr is not the package PrismRT was built with")
    message(FATAL_ERROR "another pxr_DIR was not refused as expected (${_result}): ${_output}")
endif()
if(NOT _output MATCHES "pxr_DIR is '[^']*'" OR NOT _output MATCHES "built with '[^']+'")
    message(FATAL_ERROR "the mismatch message names no directories: ${_output}")
endif()

# PRISM_ALLOW_DEPENDENCY_MISMATCH=ON accepts another OpenImageIO (here a config that includes the build's)
# and keeps the defaults of the other packages.
foreach(_entry IN LISTS PACKAGE_DIRS)
    if(_entry MATCHES "^OpenImageIO=(.+)$")
        file(WRITE "${WORK}/pinned/oiio/OpenImageIOConfig.cmake"
            "include(\"${CMAKE_MATCH_1}/OpenImageIOConfig.cmake\")\n")
    endif()
endforeach()
if(EXISTS "${WORK}/pinned/oiio/OpenImageIOConfig.cmake")
    execute_process(COMMAND "${CMAKE_COMMAND}" -S "${WORK}/pinned" -B "${WORK}/pinned/override" ${_generator}
                            "-DCMAKE_PREFIX_PATH=${_install}" "-DOpenImageIO_DIR=${WORK}/pinned/oiio"
                    RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _output)
    string(REGEX REPLACE "[ \n]+" " " _output "${_output}")
    if(_result EQUAL 0 OR NOT _output MATCHES "OpenImageIO is not the package PrismRT was built with")
        message(FATAL_ERROR "another OpenImageIO_DIR was not refused as expected (${_result}): ${_output}")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -S "${WORK}/pinned" -B "${WORK}/pinned/allowed" ${_generator}
                            "-DCMAKE_PREFIX_PATH=${_install}" "-DOpenImageIO_DIR=${WORK}/pinned/oiio"
                            -DPRISM_ALLOW_DEPENDENCY_MISMATCH=ON
                    RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _output)
    if(_result)
        message(FATAL_ERROR "overriding OpenImageIO_DIR with PRISM_ALLOW_DEPENDENCY_MISMATCH=ON failed: ${_output}")
    endif()
endif()

# Windows finds prism.dll and prism_usd.dll in the install's bin (as the installed prism_env.ps1 sets);
# Linux through the run paths. On macOS the installed libraries name only @loader_path, so the
# programs run after the installed bin/prism_env.sh, which puts the dependencies on the library path.
if(WIN32)
    set(ENV{PATH} "${_install}/bin;$ENV{PATH}")
endif()
foreach(_program prism_package_core prism_package_usd prism_package_io prism_package_gltf prism_package_obj)
    file(GLOB_RECURSE _executable "${WORK}/build/${_program}" "${WORK}/build/${_program}.exe")
    if(NOT _executable)
        message(FATAL_ERROR "${_program} was not built")
    endif()
    list(GET _executable 0 _executable)
    set(_run "${_executable}")
    if(CMAKE_HOST_APPLE)
        set(_run /bin/bash -c ". \"$1/bin/prism_env.sh\" && exec \"$2\"" _ "${_install}" "${_executable}")
    endif()
    execute_process(COMMAND ${_run} RESULT_VARIABLE _result)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "${_program} failed: ${_result}")
    endif()
endforeach()
# RENDER_SCENE given: prism_package_render renders it (RENDER_CAMERA, RENDER_SIZE "<width> <height>",
# RENDER_SPP) into RENDER_OUTPUT, for prism_sdk_render_match.
if(RENDER_SCENE)
    file(GLOB_RECURSE _executable "${WORK}/build/prism_package_render" "${WORK}/build/prism_package_render.exe")
    if(NOT _executable)
        message(FATAL_ERROR "prism_package_render was not built")
    endif()
    list(GET _executable 0 _executable)
    separate_arguments(_size UNIX_COMMAND "${RENDER_SIZE}")
    set(_arguments "${RENDER_SCENE}" "${RENDER_CAMERA}" ${_size} "${RENDER_SPP}" "${RENDER_OUTPUT}")
    set(_run "${_executable}" ${_arguments})
    if(CMAKE_HOST_APPLE)
        set(_run /bin/bash -c ". \"$1/bin/prism_env.sh\" && shift && exec \"$@\"" _ "${_install}" "${_executable}"
            ${_arguments})
    endif()
    file(REMOVE "${RENDER_OUTPUT}")
    execute_process(COMMAND ${_run} RESULT_VARIABLE _result)
    if(NOT _result EQUAL 0 OR NOT EXISTS "${RENDER_OUTPUT}")
        message(FATAL_ERROR "prism_package_render failed: ${_result}")
    endif()
endif()
message(STATUS "sdk package: ok")
