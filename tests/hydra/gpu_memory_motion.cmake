# A shutter instant that does not fit in the GPU's memory, in an offline Hydra
# render: its pass is no sample, and the image is the CPU device's.
# PRISM_GPU_SIMULATE_ALLOCATION_FAILURE=<n> only simulates the shortage.
# -DRENDER=<prism_hydra_render> -DCOMPARE=<prism_compare_images> -DSCENE=<usda> -DOUT=<directory>
# -DDEVICE=<vulkan|metal>
file(REMOVE_RECURSE "${OUT}")
file(MAKE_DIRECTORY "${OUT}")

function(render device failure output)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env "PRISM_DEVICE=${device}" "PRISM_GPU_SIMULATE_ALLOCATION_FAILURE=${failure}"
            "PRISM_GPU_STRICT=0" "${RENDER}" "${SCENE}" /World/Camera "${output}" 48 48 4 --adaptive-threshold 0 --time 1
        RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 300)
    set(log "${out}\n${err}")
    if(NOT result MATCHES "^[01]$" OR log MATCHES "device lost")
        message(FATAL_ERROR "the render ended with ${result} (allocation ${failure}):\n${log}")
    endif()
    set(result "${result}" PARENT_SCOPE)
    set(log "${log}" PARENT_SCOPE)
endfunction()

render(cpu 0 "${OUT}/cpu.exr")
if(NOT result EQUAL 0 OR NOT EXISTS "${OUT}/cpu.exr")
    message(FATAL_ERROR "the CPU render failed (${result}):\n${log}")
endif()

# The first n that no allocation of the render reaches.
set(low 1)
set(high 512)
set(rendered 0)
while(low LESS high)
    math(EXPR n "(${low} + ${high}) / 2")
    render(${DEVICE} ${n} "${OUT}/search.exr")
    if(result EQUAL 0 AND log MATCHES "Render stat prismDevice: ${DEVICE}")
        set(high ${n})
        set(rendered ${n})
    else()
        math(EXPR low "${n} + 1")
    endif()
endwhile()
if(NOT rendered EQUAL low)
    message(FATAL_ERROR "no render on ${DEVICE} up to allocation ${low}:\n${log}")
endif()

# Down from there, a failed render buffer ends the render with an error; the
# first failure that falls back to the CPU is one of the shutter instant.
foreach(n RANGE ${low} 1)
    set(failure ${n})
    render(${DEVICE} ${n} "${OUT}/fallback.exr")
    if(result EQUAL 0 AND log MATCHES "Render stat prismDevice: cpu ")
        break()
    endif()
endforeach()
if(NOT log MATCHES "Render stat prismDevice: cpu \\([A-Za-z]+ fallback: out of GPU memory\\)" OR
   NOT log MATCHES "Render stat completedSamples: 4\r?\n")
    message(FATAL_ERROR "allocation ${failure}: not 4 samples of the CPU after a shortage:\n${log}")
endif()
execute_process(COMMAND "${COMPARE}" "${OUT}/cpu.exr" "${OUT}/fallback.exr" --exact
    RESULT_VARIABLE compared OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT compared EQUAL 0)
    message(FATAL_ERROR "allocation ${failure}: the fallback image differs from the CPU render:\n${out}\n${err}\n${log}")
endif()
