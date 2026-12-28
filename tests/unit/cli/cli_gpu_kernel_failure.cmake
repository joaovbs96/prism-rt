# A GPU kernel that cannot be built: an explicitly chosen device fails the
# render with the reason; auto warns and renders on the CPU. The kernel fails
# to compile (a missing shader compiler, a fresh cache) and, on Metal, its
# cached library cannot be loaded. In strict mode (PRISM_GPU_STRICT) the
# fallback ends the process with exit code 3 and no image.
# -DPRISMRT=<exe> -DSCENE=<usda> -DOUTPUT=<image> -DCACHE=<dir> -DDEVICE=<vulkan|metal> [-DDXC=<dxc>]
file(REMOVE_RECURSE "${CACHE}")
set(ENV{PRISM_CACHE_DIR} "${CACHE}")
unset(ENV{PRISM_DEVICE})
include("${CMAKE_CURRENT_LIST_DIR}/auto_takes_software_vulkan.cmake")
# The fallback is what this test checks; strict mode is turned on per run.
set(ENV{PRISM_GPU_STRICT} 0)
set(common --scene "${SCENE}" --camera /World/Camera --width 16 --height 16 --spp 1 --denoise none --no-progress
    --output "${OUTPUT}")

function(check_failure reason)
    file(REMOVE "${OUTPUT}")
    execute_process(COMMAND "${PRISMRT}" ${common} --device ${DEVICE} RESULT_VARIABLE result OUTPUT_VARIABLE out
        ERROR_VARIABLE err)
    if(result EQUAL 0)
        message(FATAL_ERROR "the render succeeded without a GPU kernel:\n${out}\n${err}")
    endif()
    if(NOT "${out}\n${err}" MATCHES "the ${DEVICE} device was requested and cannot render the scene[^\n]*${reason}")
        message(FATAL_ERROR "the failure does not name the device and the reason:\n${out}\n${err}")
    endif()
    if(EXISTS "${OUTPUT}")
        message(FATAL_ERROR "a failed render wrote an image")
    endif()
    execute_process(COMMAND "${PRISMRT}" ${common} --device auto RESULT_VARIABLE result OUTPUT_VARIABLE out
        ERROR_VARIABLE err)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "auto did not fall back (${result}):\n${out}\n${err}")
    endif()
    if(NOT err MATCHES "${reason}[^\n]*rendering it with the CPU device")
        message(FATAL_ERROR "auto did not warn about the fallback and its reason:\n${err}")
    endif()
    if(NOT EXISTS "${OUTPUT}")
        message(FATAL_ERROR "auto wrote no image")
    endif()
    file(REMOVE "${OUTPUT}")
    set(ENV{PRISM_GPU_STRICT} 1)
    execute_process(COMMAND "${PRISMRT}" ${common} --device auto RESULT_VARIABLE result OUTPUT_VARIABLE out
        ERROR_VARIABLE err)
    set(ENV{PRISM_GPU_STRICT} 0)
    if(NOT result EQUAL 3 OR NOT err MATCHES "PRISM_GPU_STRICT: .*${reason}" OR EXISTS "${OUTPUT}")
        message(FATAL_ERROR "strict mode must end the fallback with exit code 3 and no image (${result}):\n${out}\n${err}")
    endif()
endfunction()

# The DXC for the run that must succeed: PRISM_DXC when set, else the one the build was configured
# with (DXC), which builds configured with -DPRISM_EMBED_BUILD_PATHS=OFF do not embed.
set(dxc "$ENV{PRISM_DXC}")
if(dxc STREQUAL "" AND DXC)
    set(dxc "${DXC}")
endif()
set(ENV{PRISM_DXC} "${CACHE}/missing_dxc")
check_failure("kernel compile failed")

if(DEVICE STREQUAL "metal")
    if(dxc STREQUAL "")
        unset(ENV{PRISM_DXC})
    else()
        set(ENV{PRISM_DXC} "${dxc}")
    endif()
    execute_process(COMMAND "${PRISMRT}" ${common} --device metal RESULT_VARIABLE result ERROR_VARIABLE err)
    # The shader converter path caches metallibs, the SPIRV-Cross path MSL.
    file(GLOB_RECURSE libraries "${CACHE}/*.metallib" "${CACHE}/*.metal")
    if(NOT result EQUAL 0 OR NOT libraries)
        message(FATAL_ERROR "the kernel was not built (${result}):\n${err}")
    endif()
    foreach(library IN LISTS libraries)
        file(WRITE "${library}" "not a Metal library")
    endforeach()
    check_failure("Metal library")
endif()
