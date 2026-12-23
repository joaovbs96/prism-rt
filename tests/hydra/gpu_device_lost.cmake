# A lost GPU device (VK_ERROR_DEVICE_LOST, a Metal command buffer error)
# during a Hydra render with the
# automatic device: the delegate discards the GPU's samples and renders the
# frame on the CPU device from its first sample. The render stats say so
# (prismDevice), and the image equals a render with the CPU device. Strict
# mode (PRISM_GPU_STRICT=1) ends the process with exit code 3.
# PRISM_GPU_SIMULATE_DEVICE_LOST=<n> reports the n-th kernel wait (Vulkan) or
# kernel command buffer (Metal) as a lost device: the first is the preview's,
# later ones are the passes'.
# -DRENDER=<prism_hydra_render> -DCOMPARE=<prism_compare_images> -DSCENE=<usda> -DOUT=<directory>
# [-DBACKEND=Vulkan|Metal, the automatic device's, default Vulkan]
if(NOT BACKEND)
    set(BACKEND Vulkan)
endif()
file(REMOVE_RECURSE "${OUT}")
file(MAKE_DIRECTORY "${OUT}")

function(render device lost strict output)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env "PRISM_DEVICE=${device}" "PRISM_GPU_SIMULATE_DEVICE_LOST=${lost}"
            "PRISM_GPU_STRICT=${strict}" "PRISM_GPU_PREPARATION_PREVIEW=0"
            "${RENDER}" "${SCENE}" /World/Camera "${output}" 32 32 4 --adaptive-threshold 0
        RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 300)
    if(NOT result MATCHES "^[0-9]+$")
        message(FATAL_ERROR "prism_hydra_render did not exit by itself (${result}):\n${out}\n${err}")
    endif()
    set(result "${result}" PARENT_SCOPE)
    set(log "${out}\n${err}" PARENT_SCOPE)
endfunction()

render(cpu 0 0 "${OUT}/cpu.exr")
if(NOT result EQUAL 0 OR NOT EXISTS "${OUT}/cpu.exr")
    message(FATAL_ERROR "the CPU render failed (${result}):\n${log}")
endif()

foreach(lost 1 3)
    render(auto ${lost} 0 "${OUT}/lost_${lost}.exr")
    if(NOT result EQUAL 0 OR NOT EXISTS "${OUT}/lost_${lost}.exr")
        message(FATAL_ERROR "a lost device must fall back to the CPU (${result}, wait ${lost}):\n${log}")
    endif()
    if(NOT log MATCHES "Render stat prismDevice: cpu \\(${BACKEND} fallback: GPU device lost\\)")
        message(FATAL_ERROR "the stats must show the fallback (wait ${lost}):\n${log}")
    endif()
    # Vulkan names VK_ERROR_DEVICE_LOST, Metal the command buffer error.
    string(REGEX MATCHALL "the GPU device was lost \\(" advice "${log}")
    list(LENGTH advice count)
    if(NOT count EQUAL 1)
        message(FATAL_ERROR "the lost device advice was printed ${count} times, not once (wait ${lost}):\n${log}")
    endif()
    execute_process(COMMAND "${COMPARE}" "${OUT}/cpu.exr" "${OUT}/lost_${lost}.exr" --exact
        RESULT_VARIABLE compared OUTPUT_VARIABLE out ERROR_VARIABLE cerr)
    if(NOT compared EQUAL 0)
        message(FATAL_ERROR "the fallback image differs from the CPU render (wait ${lost}):\n${out}\n${cerr}\n${log}")
    endif()
endforeach()

# The same after a submission that timed out (Vulkan).
if(BACKEND STREQUAL Vulkan)
    set(ENV{PRISM_GPU_SIMULATE_TIMEOUT} 1)
    render(auto 0 0 "${OUT}/timeout.exr")
    unset(ENV{PRISM_GPU_SIMULATE_TIMEOUT})
    if(NOT result EQUAL 0 OR NOT log MATCHES "did not finish a submission")
        message(FATAL_ERROR "a GPU timeout must fall back to the CPU (${result}):\n${log}")
    endif()
    execute_process(COMMAND "${COMPARE}" "${OUT}/cpu.exr" "${OUT}/timeout.exr" --exact
        RESULT_VARIABLE compared OUTPUT_VARIABLE out ERROR_VARIABLE cerr)
    if(NOT compared EQUAL 0)
        message(FATAL_ERROR "the image after a timeout differs from the CPU render:\n${out}\n${cerr}\n${log}")
    endif()
endif()

render(auto 1 1 "${OUT}/strict.exr")
if(NOT result EQUAL 3 OR NOT log MATCHES "PRISM_GPU_STRICT: ending the process")
    message(FATAL_ERROR "strict mode must end the process with exit code 3 (${result}):\n${log}")
endif()
