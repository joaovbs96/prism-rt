# A scene the Vulkan device rejects up front (more images than it can bind;
# PRISM_VULKAN_MAX_IMAGES=0 forces it) renders on the CPU device: the
# render succeeds, the rejection names the counts, comes before the kernel
# compile and image uploads, and the GPU scene is released before the CPU
# device renders.
# Usage: cmake -DRENDER=<prism_hydra_render> -DSCENE=<usda> -DCAMERA=<path>
#              -DOUTPUT=<exr> [-DARGS=<render options>] -P vulkan_fallback_test.cmake
execute_process(
    COMMAND "${RENDER}" "${SCENE}" "${CAMERA}" "${OUTPUT}" 64 64 8 ${ARGS}
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
set(log "${output}\n${errors}")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "render failed (${result}):\n${log}")
endif()
if(NOT EXISTS "${OUTPUT}")
    message(FATAL_ERROR "no image was written:\n${log}")
endif()
foreach(expected
        "too many images for the Vulkan device: [0-9]+ (or more )?images, the limit is 0"
        "rendering it with the CPU device"
        "released the GPU scene")
    if(NOT log MATCHES "${expected}")
        message(FATAL_ERROR "missing \"${expected}\" in:\n${log}")
    endif()
endforeach()
foreach(unexpected "compiling the GPU kernel" "images \\([0-9]+ uploaded" "acceleration structures [0-9]")
    if(log MATCHES "${unexpected}")
        message(FATAL_ERROR "the rejected scene still reached \"${unexpected}\":\n${log}")
    endif()
endforeach()
