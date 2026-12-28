# A denoising Hydra render on Vulkan: the light AOV variant of the compute
# kernel compiles to SPIR-V alongside the scene's kernel (the delegate asks
# for the light AOVs from its first pass), so when the first denoise needs
# the variant its SPIR-V is already in the cache. The compute kernel is
# pinned: the size rule picks callables on some devices, which have no kernel
# SPIR-V to share.
# -DRENDER=<prism_hydra_render> -DSCENE=<scene.usda> -DCACHE=<empty cache directory> -DOUT=<output directory>
file(REMOVE_RECURSE "${CACHE}")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env PRISM_DEVICE=vulkan "PRISM_CACHE_DIR=${CACHE}" PRISM_LOAD_PROFILE=1 PRISM_VULKAN_CALLABLES=0
        "${RENDER}" "${SCENE}" --render-settings /Render/Settings "${OUT}" --spp 16
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "render failed (${result}):\n${out}\n${err}")
endif()
string(REGEX MATCHALL "mark vulkan\\.pipeline callables=0 spirv_s=[0-9.]+" pipelines "${out}${err}")
list(LENGTH pipelines count)
if(NOT count EQUAL 2)
    message(FATAL_ERROR "expected the kernel and its light AOV variant (2 compute pipelines), got ${count}:\n${out}\n${err}")
endif()
list(GET pipelines 1 variant)
string(REGEX REPLACE ".*spirv_s=" "" seconds "${variant}")
# Read from the cache: milliseconds. A compile after the kernel's takes seconds.
if(seconds GREATER 0.5)
    message(FATAL_ERROR "the light AOV variant's SPIR-V was compiled after the kernel (${seconds} s), not alongside it")
endif()
message(STATUS "light AOV variant SPIR-V from the cache in ${seconds} s")
