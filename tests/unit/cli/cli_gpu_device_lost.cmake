# A lost GPU device (VK_ERROR_DEVICE_LOST, a Metal command buffer error)
# during a CLI render:
# - with --device vulkan or metal the render fails with an error that names it,
#   and writes no image;
# - with the automatic device the GPU's samples are discarded and the frame
#   renders again on the CPU device from its first sample, with one warning:
#   the image equals a render with --device cpu;
# - in strict mode (PRISM_GPU_STRICT=1) the fallback ends the process with
#   exit code 3 and no image, without the CPU fallback warning.
# Each run says once what a lost device most likely means.
# PRISM_GPU_SIMULATE_DEVICE_LOST=<n> reports the n-th kernel wait (Vulkan) or
# kernel command buffer (Metal) as a lost device.
# -DPRISMRT=<exe> -DCOMPARE=<prism_compare_images> -DSCENE=<usda> -DOUTPUT=<png>
# [-DDEVICE=vulkan|metal, default vulkan]
if(NOT DEVICE)
    set(DEVICE vulkan)
endif()
unset(ENV{PRISM_DEVICE})
include("${CMAKE_CURRENT_LIST_DIR}/auto_takes_software_vulkan.cmake")
unset(ENV{PRISM_GPU_STRICT})
get_filename_component(dir "${OUTPUT}" DIRECTORY)
get_filename_component(name "${OUTPUT}" NAME_WE)
set(gpuImage "${dir}/${name}_auto.exr")
set(cpuImage "${dir}/${name}_cpu.exr")
set(common --scene "${SCENE}" --camera /World/Camera --width 32 --height 32 --spp 4 --adaptive-threshold 0
    --seed 7 --denoise none --no-progress)

function(run device lost output)
    file(REMOVE "${output}")
    set(ENV{PRISM_GPU_SIMULATE_DEVICE_LOST} ${lost})
    execute_process(COMMAND "${PRISMRT}" ${common} --device ${device} --output "${output}"
        RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 120)
    if(NOT result MATCHES "^[0-9]+$")
        message(FATAL_ERROR "PrismRT did not exit by itself after a lost device (${result}):\n${err}")
    endif()
    set(result "${result}" PARENT_SCOPE)
    set(err "${err}" PARENT_SCOPE)
    set(log "${out}\n${err}" PARENT_SCOPE)
endfunction()

function(advised_once)
    # Vulkan names VK_ERROR_DEVICE_LOST, Metal the command buffer error.
    string(REGEX MATCHALL "the GPU device was lost \\(" advice "${err}")
    list(LENGTH advice count)
    if(NOT count EQUAL 1)
        message(FATAL_ERROR "the lost device advice was printed ${count} times, not once:\n${err}")
    endif()
endfunction()

# The explicitly chosen device: an error.
run(${DEVICE} 1 "${OUTPUT}")
if(result EQUAL 0)
    message(FATAL_ERROR "PrismRT exited 0 after a lost device with --device ${DEVICE}:\n${log}")
endif()
if(NOT err MATCHES "GPU render failed at sample 1 of 4 \\(32x32[^\n]*device lost")
    message(FATAL_ERROR "missing the lost device message:\n${err}")
endif()
advised_once()
if(EXISTS "${OUTPUT}")
    message(FATAL_ERROR "PrismRT wrote ${OUTPUT} after a lost device with --device ${DEVICE}")
endif()

# The automatic device: the CPU renders the frame. The device is lost at the
# first dispatch and, in a second run, at a later one (after GPU samples).
run(cpu 0 "${cpuImage}")
if(NOT result EQUAL 0 OR NOT EXISTS "${cpuImage}")
    message(FATAL_ERROR "the CPU render failed (${result}):\n${log}")
endif()
foreach(lost 1 2)
    run(auto ${lost} "${gpuImage}")
    if(NOT result EQUAL 0 OR NOT EXISTS "${gpuImage}")
        message(FATAL_ERROR "auto did not fall back to the CPU after a lost device (${result}, wait ${lost}):\n${log}")
    endif()
    advised_once()
    # Matched apart: the warning's ";" would split a list of matches.
    string(REGEX MATCHALL "rendering it with the CPU device" warnings "${err}")
    list(LENGTH warnings count)
    if(NOT count EQUAL 1 OR NOT err MATCHES "\\(GPU device lost\\); rendering it with the CPU device")
        message(FATAL_ERROR "auto must warn once about the fallback (${count} warnings, wait ${lost}):\n${err}")
    endif()
    if(err MATCHES "GPU render failed")
        message(FATAL_ERROR "auto reported the lost device as a failed render (wait ${lost}):\n${err}")
    endif()
    if(COMPARE)
        execute_process(COMMAND "${COMPARE}" "${cpuImage}" "${gpuImage}" --exact
            RESULT_VARIABLE compared OUTPUT_VARIABLE out ERROR_VARIABLE cerr)
        if(NOT compared EQUAL 0)
            message(FATAL_ERROR "the fallback image differs from the CPU render (wait ${lost}):\n${out}\n${cerr}")
        endif()
    endif()
endforeach()

# Strict mode: the fallback is an error.
set(ENV{PRISM_GPU_STRICT} 1)
run(auto 1 "${gpuImage}")
unset(ENV{PRISM_GPU_STRICT})
if(NOT result EQUAL 3 OR EXISTS "${gpuImage}" OR NOT err MATCHES "PRISM_GPU_STRICT: [^\n]*device lost")
    message(FATAL_ERROR "strict mode must end the process with exit code 3 and no image (${result}):\n${log}")
endif()
if(err MATCHES "rendering it with the CPU device")
    message(FATAL_ERROR "strict mode renders nothing on the CPU, yet said it would:\n${err}")
endif()
