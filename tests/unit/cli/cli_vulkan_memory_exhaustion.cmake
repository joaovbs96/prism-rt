# The Vulkan device out of memory: an allocation that fails (the test hook
# PRISM_TEST_GPU_ALLOCATION_FAILURE) or a scene over the device's memory
# budget (PRISM_TEST_GPU_MEMORY_BUDGET_MIB) fails the render with an
# out-of-device-memory error that names the memory needed and free, never
# loses the device, writes no image, and auto renders the scene on the CPU
# instead, as Hydra does. A denoiser out of memory keeps the render and
# denoises it on the CPU.
# -DPRISMRT=<exe> [-DHYDRA_RENDER=<exe> -DCOMPARE=<exe>] [-DGPU_DENOISER=ON] -DSCENE=<usda> -DOUTPUT=<image>
# -DCACHE=<dir>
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
    if("${out}\n${err}" MATCHES "device lost")
        message(FATAL_ERROR "the device was lost:\n${out}\n${err}")
    endif()
    set(${result_var} "${result}" PARENT_SCOPE)
    set(${log_var} "${out}\n${err}" PARENT_SCOPE)
endfunction()

# A failed render returns 1: a crash returns a signal (a string) or another code.
function(check_out_of_memory what)
    render(vulkan result log --denoise none)
    if(NOT result STREQUAL "1")
        message(FATAL_ERROR "${what}: the Vulkan render did not fail cleanly (${result}):\n${log}")
    endif()
    if(NOT log MATCHES "out of device memory: [^\n]*: [0-9]+ MiB needed, [0-9]+ MiB free of the device's [0-9]+ MiB budget")
        message(FATAL_ERROR "${what}: the failure does not name the device memory needed and free:\n${log}")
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

render(vulkan result log --denoise none)
if(NOT result STREQUAL "0" OR NOT EXISTS "${OUTPUT}")
    message(FATAL_ERROR "the Vulkan render without a test hook failed (${result}):\n${log}")
endif()

foreach(kind scene structure)
    set(ENV{PRISM_TEST_GPU_ALLOCATION_FAILURE} ${kind})
    check_out_of_memory("${kind} allocation")
endforeach()
unset(ENV{PRISM_TEST_GPU_ALLOCATION_FAILURE})

set(ENV{PRISM_TEST_GPU_MEMORY_BUDGET_MIB} 1)
check_out_of_memory("a 1 MiB budget")
unset(ENV{PRISM_TEST_GPU_MEMORY_BUDGET_MIB})

# The checks below need the comparison tool and the Hydra renderer.
if(NOT COMPARE OR NOT HYDRA_RENDER)
    return()
endif()

# The denoiser out of memory: the render stays and denoises on the CPU, as
# PRISM_GPU_DENOISER=cpu does, bit for bit. Without a GPU denoiser in the
# build the device denoises on the CPU in any case.
set(ENV{PRISM_GPU_DENOISER} cpu)
render(vulkan result log --denoise replace)
unset(ENV{PRISM_GPU_DENOISER})
if(NOT result STREQUAL "0" OR NOT EXISTS "${OUTPUT}")
    message(FATAL_ERROR "the render denoised on the CPU failed (${result}):\n${log}")
endif()
file(RENAME "${OUTPUT}" "${OUTPUT}.cpu.exr")
set(ENV{PRISM_TEST_GPU_ALLOCATION_FAILURE} denoise)
render(vulkan result log --denoise replace)
unset(ENV{PRISM_TEST_GPU_ALLOCATION_FAILURE})
if(NOT result STREQUAL "0" OR NOT EXISTS "${OUTPUT}")
    message(FATAL_ERROR "denoise allocation: the render did not keep its image (${result}):\n${log}")
endif()
if(GPU_DENOISER AND NOT log MATCHES
       "the GPU denoiser failed \\([^\n]*out of device memory[^\n]*\\); denoising on the CPU instead")
    message(FATAL_ERROR "denoise allocation: no warning about the CPU fallback and its reason:\n${log}")
endif()
execute_process(COMMAND "${COMPARE}" "${OUTPUT}.cpu.exr" "${OUTPUT}" --exact RESULT_VARIABLE result
    OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "denoise allocation: the image differs from the CPU denoiser's:\n${out}${err}")
endif()

# Hydra: the scene out of memory renders on the CPU, and the prismDevice
# statistic says why.
set(ENV{PRISM_TEST_GPU_ALLOCATION_FAILURE} scene)
set(ENV{PRISM_DEVICE} vulkan)
file(REMOVE "${OUTPUT}")
execute_process(COMMAND "${HYDRA_RENDER}" "${SCENE}" /World/Camera "${OUTPUT}" 32 32 1 --adaptive-threshold 0
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
unset(ENV{PRISM_DEVICE})
unset(ENV{PRISM_TEST_GPU_ALLOCATION_FAILURE})
if(NOT result STREQUAL "0" OR NOT EXISTS "${OUTPUT}")
    message(FATAL_ERROR "Hydra: the scene out of memory did not render on the CPU (${result}):\n${out}\n${err}")
endif()
if(NOT out MATCHES "Render stat prismDevice: cpu \\(Vulkan fallback: [^\n]*out of device memory")
    message(FATAL_ERROR "Hydra: the prismDevice statistic does not give the reason:\n${out}")
endif()
if(NOT out MATCHES "Render stat renderError: \n")
    message(FATAL_ERROR "Hydra: the CPU render reported an error:\n${out}")
endif()
