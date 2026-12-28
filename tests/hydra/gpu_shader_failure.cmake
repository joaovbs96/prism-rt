# GPU shader failures in a Hydra render are visible in the render stats.
# PRISM_TEST_BROKEN_SHADER=1 breaks every kernel: the render falls back to
# the CPU (prismDevice says so) and prismGpuShaderFailures counts it. =2 breaks
# only the light AOV variant: the colour still renders on the GPU, the AOVs
# are dropped and the failure is counted. Strict mode (PRISM_GPU_STRICT) ends
# the process with exit code 3.
# -DRENDER=<prism_hydra_render> -DSCENE=<scene.usda> -DCACHE=<dir> -DOUT=<output directory> -DDEVICE=<vulkan|metal>
function(render broken strict)
    file(REMOVE_RECURSE "${CACHE}")
    file(REMOVE_RECURSE "${OUT}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env PRISM_DEVICE=${DEVICE} "PRISM_CACHE_DIR=${CACHE}"
            "PRISM_TEST_BROKEN_SHADER=${broken}" "PRISM_GPU_STRICT=${strict}"
            "${RENDER}" "${SCENE}" --render-settings /Render/Settings "${OUT}" --spp 4
        RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    set(result "${result}" PARENT_SCOPE)
    set(log "${out}\n${err}" PARENT_SCOPE)
endfunction()

render(1 0)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "a broken kernel must fall back to the CPU (${result}):\n${log}")
endif()
if(NOT log MATCHES "Render stat prismGpuShaderFailures: [1-9]" OR NOT log MATCHES "Render stat prismDevice: cpu \\([A-Za-z]+ fallback"
   OR NOT log MATCHES "kPrismTestUndefinedName")
    message(FATAL_ERROR "the stats must show the fallback and the shader failure:\n${log}")
endif()

render(2 0)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "a broken light AOV variant must not fail the render (${result}):\n${log}")
endif()
if(NOT log MATCHES "Render stat prismGpuShaderFailures: [1-9]" OR NOT log MATCHES "Render stat prismDevice: ${DEVICE}"
   OR NOT log MATCHES "light AOV kernel")
    message(FATAL_ERROR "the stats must show the light AOV failure with the colour still on the GPU:\n${log}")
endif()

render(1 1)
if(NOT result EQUAL 3 OR NOT log MATCHES "PRISM_GPU_STRICT: ending the process")
    message(FATAL_ERROR "strict mode must end the process with exit code 3 (${result}):\n${log}")
endif()
