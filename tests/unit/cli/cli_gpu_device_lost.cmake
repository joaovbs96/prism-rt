# A lost GPU device (VK_ERROR_DEVICE_LOST) must stop a CLI render that asked
# for the Vulkan device with an error that names it, write no image, and say
# once what a lost device most likely means.
# PRISM_GPU_SIMULATE_DEVICE_LOST=1 reports the first kernel wait as a lost device.
# -DPRISMRT=<exe> -DSCENE=<usda> -DOUTPUT=<png>
file(REMOVE "${OUTPUT}")
set(ENV{PRISM_GPU_SIMULATE_DEVICE_LOST} 1)
execute_process(
    COMMAND "${PRISMRT}" --scene "${SCENE}" --camera /World/Camera --width 32 --height 32 --spp 4 --adaptive-threshold 0
            --device vulkan --output "${OUTPUT}"
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 120)
if(result EQUAL 0)
    message(FATAL_ERROR "PrismRT exited 0 after a lost device:\n${out}\n${err}")
endif()
if(NOT result MATCHES "^[0-9]+$")
    message(FATAL_ERROR "PrismRT did not exit by itself after a lost device (${result}):\n${err}")
endif()
if(NOT err MATCHES "GPU render failed at sample 1 of 4 \\(32x32[^\n]*device lost")
    message(FATAL_ERROR "missing the lost device message:\n${err}")
endif()
string(REGEX MATCHALL "the GPU device was lost \\(VK_ERROR_DEVICE_LOST\\)" advice "${err}")
list(LENGTH advice count)
if(NOT count EQUAL 1)
    message(FATAL_ERROR "the lost device advice was printed ${count} times, not once:\n${err}")
endif()
if(EXISTS "${OUTPUT}")
    message(FATAL_ERROR "PrismRT wrote ${OUTPUT} after a lost device")
endif()
