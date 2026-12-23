# A GPU denoise that fails (here as a lost device would) must not fail the
# render: the CLI warns, denoises the image on the CPU, writes it and exits 0,
# and says once what a lost device most likely means.
# PRISM_GPU_SIMULATE_DENOISE_FAILURE=lost fails the first GPU denoise.
# -DPRISMRT=<exe> -DSCENE=<usda> [-DDEVICE=vulkan|metal, default vulkan] -DOUTPUT=<exr>
if(NOT DEVICE)
    set(DEVICE vulkan)
endif()
file(REMOVE "${OUTPUT}")
set(ENV{PRISM_GPU_SIMULATE_DENOISE_FAILURE} lost)
execute_process(
    COMMAND "${PRISMRT}" --scene "${SCENE}" --camera /World/Camera --width 32 --height 32 --spp 4 --adaptive-threshold 0
            --device ${DEVICE} --denoise replace --output "${OUTPUT}"
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 300)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "PrismRT failed after a failed GPU denoise (${result}):\n${out}\n${err}")
endif()
if(NOT err MATCHES "warning: the GPU denoiser failed \\([^\n]*device lost\\); denoising with OIDN's CPU device")
    message(FATAL_ERROR "missing the denoiser fallback warning:\n${err}")
endif()
# Vulkan names VK_ERROR_DEVICE_LOST, Metal the command buffer error.
string(REGEX MATCHALL "the GPU device was lost \\(" advice "${err}")
list(LENGTH advice count)
if(NOT count EQUAL 1)
    message(FATAL_ERROR "the lost device advice was printed ${count} times, not once:\n${err}")
endif()
if(NOT EXISTS "${OUTPUT}")
    message(FATAL_ERROR "PrismRT wrote no image after the CPU denoise")
endif()
