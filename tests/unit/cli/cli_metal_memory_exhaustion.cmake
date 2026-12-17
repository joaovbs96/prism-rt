# The Metal device out of memory: an allocation that fails (the test hook
# PRISM_TEST_GPU_ALLOCATION_FAILURE) or a scene over the device's budget
# (PRISM_TEST_GPU_MEMORY_BUDGET_MIB) fails the render with an
# out-of-device-memory error instead of crashing, writes no image, and auto
# renders the scene on the CPU instead. A denoiser out of memory fails the
# render with that error or denoises on the CPU, never crashes.
# -DPRISMRT=<exe> -DSCENE=<usda> -DOUTPUT=<image> -DCACHE=<dir>
file(REMOVE_RECURSE "${CACHE}")
set(ENV{PRISM_CACHE_DIR} "${CACHE}")
unset(ENV{PRISM_DEVICE})
unset(ENV{PRISM_TEST_GPU_ALLOCATION_FAILURE})
unset(ENV{PRISM_TEST_GPU_MEMORY_BUDGET_MIB})
set(common --scene "${SCENE}" --camera /World/Camera --width 32 --height 32 --spp 1 --adaptive-threshold 0
    --no-progress --output "${OUTPUT}")

function(render device result_var log_var)
    file(REMOVE "${OUTPUT}")
    execute_process(COMMAND "${PRISMRT}" ${common} --device ${device} ${ARGN} RESULT_VARIABLE result
        OUTPUT_VARIABLE out ERROR_VARIABLE err)
    set(${result_var} "${result}" PARENT_SCOPE)
    set(${log_var} "${out}\n${err}" PARENT_SCOPE)
endfunction()

# A failed render returns 1: a crash returns a signal (a string) or another code.
function(check_out_of_memory what)
    render(metal result log --denoise none)
    if(NOT result STREQUAL "1")
        message(FATAL_ERROR "${what}: the Metal render did not fail cleanly (${result}):\n${log}")
    endif()
    if(NOT log MATCHES "out of device memory")
        message(FATAL_ERROR "${what}: the failure does not say the device ran out of memory:\n${log}")
    endif()
    if(EXISTS "${OUTPUT}")
        message(FATAL_ERROR "${what}: a failed render wrote an image")
    endif()
    render(auto result log --denoise none)
    if(NOT result STREQUAL "0" OR NOT EXISTS "${OUTPUT}")
        message(FATAL_ERROR "${what}: auto did not render on the CPU (${result}):\n${log}")
    endif()
    if(NOT log MATCHES "out of device memory[^\n]*rendering it with the CPU device")
        message(FATAL_ERROR "${what}: auto did not warn about the fallback and its reason:\n${log}")
    endif()
endfunction()

render(metal result log --denoise none)
if(NOT result STREQUAL "0" OR NOT EXISTS "${OUTPUT}")
    message(FATAL_ERROR "the Metal render without a test hook failed (${result}):\n${log}")
endif()

foreach(kind scene structure)
    set(ENV{PRISM_TEST_GPU_ALLOCATION_FAILURE} ${kind})
    check_out_of_memory("${kind} allocation")
endforeach()
unset(ENV{PRISM_TEST_GPU_ALLOCATION_FAILURE})

set(ENV{PRISM_TEST_GPU_MEMORY_BUDGET_MIB} 1)
check_out_of_memory("a 1 MiB budget")
unset(ENV{PRISM_TEST_GPU_MEMORY_BUDGET_MIB})

# The denoiser: the render fails with the error, or denoises on the CPU.
set(ENV{PRISM_TEST_GPU_ALLOCATION_FAILURE} denoise)
render(metal result log --denoise replace)
if(result STREQUAL "0")
    if(NOT EXISTS "${OUTPUT}")
        message(FATAL_ERROR "denoise allocation: the render succeeded without an image:\n${log}")
    endif()
elseif(result STREQUAL "1")
    if(NOT log MATCHES "out of device memory")
        message(FATAL_ERROR "denoise allocation: the failure does not say the device ran out of memory:\n${log}")
    endif()
else()
    message(FATAL_ERROR "denoise allocation: the render did not end cleanly (${result}):\n${log}")
endif()
unset(ENV{PRISM_TEST_GPU_ALLOCATION_FAILURE})
