# A scene that does not fit in the GPU's memory. Whichever allocation fails,
# an explicitly chosen device ends the render with an out-of-memory error
# (exit code 1, no image); auto warns and renders on the CPU, as Hydra does.
# No memory is taken: PRISM_GPU_SIMULATE_ALLOCATION_FAILURE=<n> fails the n-th
# GPU allocation and every later one, PRISM_GPU_FREE_MEMORY_MIB lowers the
# free memory a scene is checked against.
# -DPRISMRT=<exe> -DSCENE=<usda> -DOUTPUT=<image> -DDEVICE=<vulkan|metal> [-DHYDRA_RENDER=<exe>]
unset(ENV{PRISM_DEVICE})
unset(ENV{PRISM_GPU_FREE_MEMORY_MIB})
# The fallback is part of what this test checks.
set(ENV{PRISM_GPU_STRICT} 0)

macro(run)
    file(REMOVE "${OUTPUT}")
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    set(log "${out}\n${err}")
    if(log MATCHES "device lost")
        message(FATAL_ERROR "the device was lost:\n${log}")
    endif()
endmacro()

macro(render device)
    run("${PRISMRT}" --scene "${SCENE}" --camera /World/Camera --width 32 --height 32 --spp 1 --adaptive-threshold 0
        --denoise none --no-progress --device ${device} --output "${OUTPUT}")
endmacro()

# 1 is the code of an error; a crash has another one, or a signal's name.
function(check_error what)
    if(NOT result STREQUAL "1" OR NOT log MATCHES "PrismRT: [^\n]*out of device memory: " OR EXISTS "${OUTPUT}")
        message(FATAL_ERROR "${what}: not an out-of-memory error without an image (${result}):\n${log}")
    endif()
endfunction()

function(check_fallback what)
    if(NOT result STREQUAL "0" OR NOT EXISTS "${OUTPUT}" OR
       NOT log MATCHES "\\(out of GPU memory\\); rendering it with the CPU device")
        message(FATAL_ERROR "${what}: auto did not warn and render on the CPU (${result}):\n${log}")
    endif()
endfunction()

# From the first allocation on, until the render needs fewer than n.
set(failures 0)
foreach(n 1 2 3 5 8 13 21 34 55 89 144 233 377 610)
    set(ENV{PRISM_GPU_SIMULATE_ALLOCATION_FAILURE} ${n})
    render(${DEVICE})
    if(result STREQUAL "0")
        break()
    endif()
    check_error("allocation ${n}")
    math(EXPR failures "${failures} + 1")
endforeach()
if(NOT result STREQUAL "0" OR NOT EXISTS "${OUTPUT}" OR failures LESS 5)
    message(FATAL_ERROR "the render failed ${failures} times, then ended with ${result}:\n${log}")
endif()

set(ENV{PRISM_GPU_SIMULATE_ALLOCATION_FAILURE} 1)
render(auto)
check_fallback("allocation 1")
if(HYDRA_RENDER)
    set(ENV{PRISM_DEVICE} ${DEVICE})
    run("${HYDRA_RENDER}" "${SCENE}" /World/Camera "${OUTPUT}" 32 32 1 --adaptive-threshold 0)
    unset(ENV{PRISM_DEVICE})
    if(NOT result STREQUAL "0" OR NOT EXISTS "${OUTPUT}" OR
       NOT out MATCHES "Render stat prismDevice: cpu \\([A-Za-z]+ fallback: out of GPU memory\\)" OR
       NOT out MATCHES "Render stat renderError: \r?\n")
        message(FATAL_ERROR "Hydra did not render on the CPU and say why (${result}):\n${log}")
    endif()
endif()
unset(ENV{PRISM_GPU_SIMULATE_ALLOCATION_FAILURE})

set(ENV{PRISM_GPU_FREE_MEMORY_MIB} 0)
render(${DEVICE})
check_error("no free memory")
render(auto)
check_fallback("no free memory")
