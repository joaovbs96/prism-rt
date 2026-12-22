# Runs prism_shader_pack (cmake/PrismShaderPack.cmake) with the core library's
# runtime DLLs on the PATH, the configured DXC and no setting that changes a
# shader's source or options.
# -DTOOL=<prism_shader_pack> -DWORK=<dir> -DOUTPUT=<file> -DNOTE=<text> -DDLL_DIRS=<dir|dir...> -DDXC=<dxc>
if(WIN32)
    string(REPLACE "|" ";" _dirs "${DLL_DIRS}")
    foreach(_dir IN LISTS _dirs)
        if(_dir)
            file(TO_NATIVE_PATH "${_dir}" _native)
            set(ENV{PATH} "${_native};$ENV{PATH}")
        endif()
    endforeach()
endif()
set(ENV{PRISM_DXC} "${DXC}")
foreach(_name IN ITEMS PRISM_SHADER_DIR PRISM_TEST_BROKEN_SHADER PRISM_VULKAN_SHADER_SALT PRISM_DXC_SPIRV_OPT
        PRISM_DF_TABLE_FILTER PRISM_VULKAN_PERSISTENT_THREADS PRISM_VULKAN_HARDWARE_CULLING
        PRISM_VULKAN_CALLABLE_SAMPLE_BATCHES PRISM_GPU_COST_PROFILE PRISM_GPU_OMIT_MEDIUM_GUIDING
        PRISM_GPU_MEDIUM_GUIDING)
    unset(ENV{${_name}})
endforeach()
execute_process(COMMAND "${TOOL}" --work "${WORK}" --output "${OUTPUT}" --note "${NOTE}" RESULT_VARIABLE _result)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "the shader pack was not written (prism_shader_pack exit ${_result})")
endif()
