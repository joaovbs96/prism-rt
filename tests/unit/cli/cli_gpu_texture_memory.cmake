# A GPU that runs out of memory while it loads a scene's textures loads them
# again within a smaller budget and renders the scene: it is not given up for the
# CPU. The hook refuses two allocations in a row, later and later in the render,
# until they are a texture's.
# -DPRISMRT=<exe> -DSCENE=<scene with textures> -DOUTPUT=<image> -DDEVICE=<vulkan|metal>
unset(ENV{PRISM_DEVICE})
foreach(n RANGE 1 120)
    math(EXPR last "${n} + 1")
    set(ENV{PRISM_GPU_SIMULATE_ALLOCATION_FAILURE} "${n}-${last}")
    file(REMOVE "${OUTPUT}")
    execute_process(COMMAND "${PRISMRT}" --scene "${SCENE}" --camera-position 0,0,6 --camera-target 0,0,0
        --width 32 --height 32 --spp 1 --adaptive-threshold 0 --denoise none --no-progress --device ${DEVICE}
        --output "${OUTPUT}" RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    set(log "${out}\n${err}")
    if(log MATCHES "out of GPU memory for the textures; loading them again within")
        if(NOT result STREQUAL "0" OR NOT EXISTS "${OUTPUT}")
            message(FATAL_ERROR "allocation ${n}: the textures were not loaded again (${result}):\n${log}")
        endif()
        return()
    endif()
    if(NOT result STREQUAL "0" AND NOT log MATCHES "out of device memory")
        message(FATAL_ERROR "allocation ${n}: not an out-of-memory error (${result}):\n${log}")
    endif()
endforeach()
message(FATAL_ERROR "no refused allocation was a texture's:\n${log}")
