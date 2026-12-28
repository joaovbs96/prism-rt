# A GPU shader that does not compile (PRISM_TEST_BROKEN_SHADER=1 makes
# the kernels name an undefined identifier): auto renders on the CPU and says
# so with DXC's error, an explicitly chosen device fails the render, and
# strict mode (PRISM_GPU_STRICT) ends the process with exit code 3 and no
# image.
# -DPRISMRT=<exe> -DSCENE=<usda> -DOUTPUT=<image> -DCACHE=<dir> -DDEVICE=<vulkan|metal>
file(REMOVE_RECURSE "${CACHE}")
set(ENV{PRISM_CACHE_DIR} "${CACHE}")
unset(ENV{PRISM_DEVICE})
include("${CMAKE_CURRENT_LIST_DIR}/auto_takes_software_vulkan.cmake")
set(ENV{PRISM_TEST_BROKEN_SHADER} 1)
set(common --scene "${SCENE}" --camera /World/Camera --width 16 --height 16 --spp 1 --adaptive-threshold 0
    --denoise none --no-progress --output "${OUTPUT}")

function(run device strict)
    file(REMOVE "${OUTPUT}")
    set(ENV{PRISM_GPU_STRICT} ${strict})
    execute_process(COMMAND "${PRISMRT}" ${common} --device ${device} RESULT_VARIABLE result OUTPUT_VARIABLE out
        ERROR_VARIABLE err)
    set(result "${result}" PARENT_SCOPE)
    set(log "${out}\n${err}" PARENT_SCOPE)
endfunction()

run(auto 0)
if(NOT result EQUAL 0 OR NOT EXISTS "${OUTPUT}")
    message(FATAL_ERROR "auto must render on the CPU (${result}):\n${log}")
endif()
if(NOT log MATCHES "kPrismTestUndefinedName" OR NOT log MATCHES "rendering it with the CPU device")
    message(FATAL_ERROR "auto must report the shader error and the fallback:\n${log}")
endif()

run(${DEVICE} 0)
if(result EQUAL 0 OR EXISTS "${OUTPUT}" OR NOT log MATCHES "the ${DEVICE} device was requested and cannot render the scene")
    message(FATAL_ERROR "an explicit ${DEVICE} device must fail the render (${result}):\n${log}")
endif()

run(auto 1)
if(NOT result EQUAL 3 OR EXISTS "${OUTPUT}" OR NOT log MATCHES "PRISM_GPU_STRICT: .*kPrismTestUndefinedName")
    message(FATAL_ERROR "strict mode must end the process with exit code 3 and no image (${result}):\n${log}")
endif()
