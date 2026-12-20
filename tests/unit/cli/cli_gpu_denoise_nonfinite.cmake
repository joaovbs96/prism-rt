# The Vulkan denoise resolve stores NaN/infinite input as 0 and leaves finite pixels unchanged:
# the hook PRISM_TEST_DENOISE_RESOLVE=poison makes the first four pixels' scales non-finite.
# -DPRISMRT -DCOMPARE -DSCENE -DOUTPUT=<prefix> [-DGUIDES_ONLY=0 for the four-entry layout]
set(ENV{PRISM_GPU_GUIDES_ONLY} "${GUIDES_ONLY}")
if(NOT GUIDES_ONLY STREQUAL "0")
    unset(ENV{PRISM_GPU_GUIDES_ONLY})
endif()
foreach(run clean poison)
    file(REMOVE "${OUTPUT}_${run}.exr")
    if(run STREQUAL "clean")
        set(ENV{PRISM_TEST_DENOISE_RESOLVE} 1)
    else()
        set(ENV{PRISM_TEST_DENOISE_RESOLVE} poison)
    endif()
    execute_process(
        COMMAND "${PRISMRT}" --scene "${SCENE}" --camera /World/Camera --width 32 --height 32 --spp 4
                --adaptive-threshold 0 --seed 1 --device vulkan --denoise replace --no-progress
                --output "${OUTPUT}_${run}.exr"
        RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 300)
    if(NOT result EQUAL 0 OR NOT EXISTS "${OUTPUT}_${run}.exr")
        message(FATAL_ERROR "PrismRT failed (${result}) in the ${run} run:\n${out}\n${err}")
    endif()
endforeach()

function(prism_check description)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${description} (${result}):\n${out}\n${err}")
    endif()
endfunction()

# Each poisoned pixel is exactly 0 (a non-finite pixel fails the check too).
foreach(x 0 1 2 3)
    math(EXPR x1 "${x} + 1")
    prism_check("pixel ${x},0 is not 0"
        "${COMPARE}" "${OUTPUT}_poison.exr" --expect-mean 0 --mean-tolerance 0 --max-value 0 --crop ${x} 0 ${x1} 1)
endforeach()
# The clean run holds light at the poisoned pixels (the poison made them 0).
prism_check("the clean run has no light at the poisoned pixels"
    "${COMPARE}" "${OUTPUT}_clean.exr" --expect-mean 0 --mean-tolerance 1e9 --min-peak 1e-6 --crop 0 0 4 1)
# Every other pixel is bit-identical.
prism_check("finite pixels changed (first row)"
    "${COMPARE}" "${OUTPUT}_clean.exr" "${OUTPUT}_poison.exr" --exact --crop 4 0 32 1)
prism_check("finite pixels changed (other rows)"
    "${COMPARE}" "${OUTPUT}_clean.exr" "${OUTPUT}_poison.exr" --exact --crop 0 1 32 32)
