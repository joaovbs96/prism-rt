# prism_sdk_release_test: the SDK part of a release package. Installs the prism_sdk component, which the
# packaging scripts add to a package, into WORK/package, then configures, builds and runs
# tests/sdk_release against that folder alone (find_package(Prism CONFIG) on it, no source tree and no
# build tree on the include or library paths).
#   cmake -DBUILD_DIR= -DCONFIG= -DSOURCE= -DWORK= -DGENERATOR= [-DPLATFORM=] [-DTOOLSET=] -P <this>
# With -DPACKAGE_DIR=<an extracted release package> that package is tested instead.
file(REMOVE_RECURSE "${WORK}")
if(PACKAGE_DIR)
    set(_package "${PACKAGE_DIR}")
else()
    set(_package "${WORK}/package")
    execute_process(COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --config "${CONFIG}"
                            --component prism_sdk --prefix "${_package}"
                    RESULT_VARIABLE _result OUTPUT_QUIET)
    if(_result)
        message(FATAL_ERROR "installing the prism_sdk component failed: ${_result}")
    endif()
endif()

# The component is the headers, the import libraries and the CMake package: no runtime library, no
# static module.
file(GLOB_RECURSE _installed RELATIVE "${_package}" "${_package}/*")
if(NOT PACKAGE_DIR)
    foreach(_file IN LISTS _installed)
        if(NOT _file MATCHES "^(include/prism/|lib(64)?/cmake/Prism/|lib(64)?/(lib)?prism(_usd)?\\.(lib|so|dylib)$)")
            message(FATAL_ERROR "the prism_sdk component installs '${_file}'")
        endif()
    endforeach()
endif()
if(NOT PACKAGE_DIR)
    # A package carries the runtime libraries itself: add the two shared libraries, as the packaging
    # scripts do, so the package's targets file finds the files it names.
    execute_process(COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --config "${CONFIG}"
                            --prefix "${WORK}/full"
                    RESULT_VARIABLE _result OUTPUT_QUIET)
    if(_result)
        message(FATAL_ERROR "installing the build failed: ${_result}")
    endif()
    file(GLOB_RECURSE _runtime RELATIVE "${WORK}/full"
        "${WORK}/full/bin/prism.dll" "${WORK}/full/bin/prism_usd.dll"
        "${WORK}/full/lib*/libprism.so*" "${WORK}/full/lib*/libprism_usd.so*"
        "${WORK}/full/lib*/libprism.dylib" "${WORK}/full/lib*/libprism_usd.dylib")
    foreach(_file IN LISTS _runtime)
        get_filename_component(_directory "${_file}" DIRECTORY)
        file(COPY "${WORK}/full/${_file}" DESTINATION "${_package}/${_directory}")
    endforeach()
endif()
foreach(_file IN ITEMS PrismConfig.cmake PrismConfigVersion.cmake PrismTargets.cmake PrismUsdTargets.cmake)
    file(GLOB_RECURSE _found "${_package}/*/cmake/Prism/${_file}")
    if(NOT _found)
        message(FATAL_ERROR "the SDK has no ${_file}")
    endif()
endforeach()
# It runs on other machines: the configuration names no directory of the build.
file(GLOB_RECURSE _config "${_package}/*/cmake/Prism/PrismConfig.cmake")
file(READ "${_config}" _text)
if(_text MATCHES "_prism_pinned_[A-Za-z0-9_]+ (\"[^\"]+\")")
    message(FATAL_ERROR "PrismConfig.cmake names a dependency's directory at the build: ${CMAKE_MATCH_1}")
endif()
file(GLOB_RECURSE _static "${_package}/*/cmake/Prism/PrismIoTargets.cmake")
if(_static AND NOT PACKAGE_DIR)
    message(FATAL_ERROR "the prism_sdk component installs the static modules' targets")
endif()

set(_generator -G "${GENERATOR}")
if(PLATFORM)
    list(APPEND _generator -A "${PLATFORM}")
endif()
if(TOOLSET)
    list(APPEND _generator -T "${TOOLSET}")
endif()

# A component the package does not carry, required: the configure fails and says which and why.
execute_process(COMMAND "${CMAKE_COMMAND}" -S "${SOURCE}/missing_component" -B "${WORK}/missing_component" ${_generator}
                        "-DCMAKE_PREFIX_PATH=${_package}"
                RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _output)
string(REGEX REPLACE "[ \t\r\n]+" " " _output "${_output}")
if(NOT _result OR NOT _output MATCHES "has no 'io' component \\(it carries the core and usd\\)")
    message(FATAL_ERROR "requiring the missing io component did not fail with its message: ${_result}\n${_output}")
endif()

# CMAKE_PREFIX_PATH is the package alone: nothing else is found.
execute_process(COMMAND "${CMAKE_COMMAND}" -S "${SOURCE}" -B "${WORK}/build" ${_generator}
                        "-DCMAKE_PREFIX_PATH=${_package}" "-DCMAKE_BUILD_TYPE=${CONFIG}"
                RESULT_VARIABLE _result)
if(_result)
    message(FATAL_ERROR "configuring the consumer failed: ${_result}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${WORK}/build" --config "${CONFIG}" RESULT_VARIABLE _result)
if(_result)
    message(FATAL_ERROR "building the consumer failed: ${_result}")
endif()

file(GLOB_RECURSE _executable "${WORK}/build/prism_release_core" "${WORK}/build/prism_release_core.exe")
if(NOT _executable)
    message(FATAL_ERROR "prism_release_core was not built")
endif()
list(GET _executable 0 _executable)
# Windows finds the DLLs on PATH (the package's bin). Linux resolves them through the run
# paths; on macOS the programs run in the environment of the package's launchers (its env_setup.sh:
# the MDL SDK and MaterialX libraries of the package) or, without a package, of the build's install
# (its bin/prism_env.sh, through which alone its libprism finds its dependencies).
if(WIN32)
    set(ENV{PATH} "${_package}/bin;$ENV{PATH}")
endif()
set(_run "${_executable}")
if(CMAKE_HOST_APPLE)
    if(PACKAGE_DIR)
        set(_environment "${_package}/env_setup.sh")
    else()
        set(_environment "${WORK}/full/bin/prism_env.sh")
    endif()
    set(_run /bin/bash -c ". \"$1\" && exec \"$2\"" _ "${_environment}" "${_executable}")
endif()
execute_process(COMMAND ${_run} RESULT_VARIABLE _result)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "prism_release_core failed: ${_result}")
endif()
message(STATUS "sdk release: ok")
