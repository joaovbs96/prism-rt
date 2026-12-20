# Runs the build's GPU shader check (cmake/PrismShaderCheck.cmake) with the
# core library's runtime DLLs on the PATH, the source tree's shaders and the
# configured DXC; a failure fails the build with DXC's messages.
# -DTOOL=<prism_shader_check> -DWORK=<dir> -DSTAMP=<file> -DDLL_DIRS=<dir|dir...> -DDXC=<dxc> -DSHADERS=<dir>
# [-DEXTRA_ARGS=<arg|arg...>] [-DEXPECT_ERROR=<regex>]
# With EXPECT_ERROR (a test of the check itself, with --inject-error) the
# check must fail with DXC's message matching the expression.
if(WIN32)
    string(REPLACE "|" ";" _dirs "${DLL_DIRS}")
    foreach(_dir IN LISTS _dirs)
        if(_dir)
            file(TO_NATIVE_PATH "${_dir}" _native)
            set(ENV{PATH} "${_native};$ENV{PATH}")
        endif()
    endforeach()
endif()
# The check compiles the sources as they are in the tree, with the build's DXC,
# whatever the environment of the build says.
set(ENV{PRISM_SHADER_DIR} "${SHADERS}")
set(ENV{PRISM_DXC} "${DXC}")
unset(ENV{PRISM_TEST_BROKEN_SHADER})
unset(ENV{PRISM_VULKAN_SHADER_SALT})
unset(ENV{PRISM_MDL_HLSL_OPTIONS})
unset(ENV{PRISM_VULKAN_PERSISTENT_THREADS})
unset(ENV{PRISM_VULKAN_HARDWARE_CULLING})
string(REPLACE "|" ";" _extra "${EXTRA_ARGS}")
if(DEFINED EXPECT_ERROR)
    execute_process(COMMAND "${TOOL}" --work "${WORK}" ${_extra} RESULT_VARIABLE _result OUTPUT_VARIABLE _out
        ERROR_VARIABLE _err)
    if(_result EQUAL 0 OR NOT "${_out}\n${_err}" MATCHES "${EXPECT_ERROR}")
        message(FATAL_ERROR "the shader check did not catch the injected error (exit ${_result}):\n${_out}\n${_err}")
    endif()
    message(STATUS "the shader check failed as expected (exit ${_result})")
    return()
endif()
execute_process(COMMAND "${TOOL}" --work "${WORK}" --stamp "${STAMP}" ${_extra} RESULT_VARIABLE _result)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "GPU shaders do not compile (prism_shader_check exit ${_result}); see the messages above. "
                        "The sources of the failed variants are in ${WORK}.")
endif()
