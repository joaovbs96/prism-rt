# A GPU submission that fails while the GPU stays in use, in an offline Hydra
# render and, with STREAMING, while the textures of a scene settle (also in the
# command line): an error that names it, exit code 1 and no image.
# PRISM_GPU_SIMULATE_SUBMISSION_FAILURE=<n> fails the n-th submission.
# -DRENDER=<prism_hydra_render> -DDEVICE=<vulkan|metal> -DSCENE=<usda> -DOUT=<directory>
# [-DPRISMRT=<exe> -DSTREAMING=<usda whose textures stream>]
file(REMOVE_RECURSE "${OUT}")
file(MAKE_DIRECTORY "${OUT}")
set(ENV{PRISM_DEVICE} ${DEVICE})
set(image "${OUT}/image.exr")

function(fails submission message)
    file(REMOVE "${image}")
    set(ENV{PRISM_GPU_SIMULATE_SUBMISSION_FAILURE} ${submission})
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 300)
    if(NOT result EQUAL 1 OR EXISTS "${image}" OR NOT "${out}\n${err}" MATCHES "${message}")
        message(FATAL_ERROR "submission ${submission}: not an error with exit code 1 and no image (${result}):\n"
            "${out}\n${err}")
    endif()
endfunction()

set(size 32 32 4 --adaptive-threshold 0)
foreach(submission 1 2 3 4)
    fails(${submission} "Render failed: [^\n]*simulated submission failure"
        "${RENDER}" "${SCENE}" /World/Camera "${image}" ${size})
endforeach()
if(STREAMING)
    set(settle "cannot settle the streamed textures: simulated submission failure")
    fails(1 "Render failed: [^\n]*${settle}" "${RENDER}" "${STREAMING}" /World/Camera "${image}" ${size})
    # The command line clears its sums first.
    fails(2 "${settle}" "${PRISMRT}" --scene "${STREAMING}" --camera /World/Camera --device ${DEVICE}
        --width 32 --height 32 --spp 4 --adaptive-threshold 0 --output "${image}")
endif()
