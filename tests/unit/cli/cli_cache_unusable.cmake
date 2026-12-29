# A cache folder that cannot be made: the run says so once, not for each material, and names the
# folder and the ways out; it exits 1, as materials are lost. --no-cache renders the same scene.
# -DPRISMRT=<exe> -DSCENE=<scene with several materials> -DOUTPUT=<dir>
file(REMOVE_RECURSE "${OUTPUT}")
file(MAKE_DIRECTORY "${OUTPUT}")
file(WRITE "${OUTPUT}/file" "not a folder")
set(common --scene "${SCENE}" --camera /World/Camera --width 16 --height 16 --spp 1 --adaptive-threshold 0
           --device cpu --no-progress --no-banner --output "${OUTPUT}/image.exr")
execute_process(COMMAND "${PRISMRT}" ${common} --cache-dir "${OUTPUT}/file/cache"
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
string(REGEX MATCHALL "cannot write to the cache folder '[^']*file/cache[^']*'[^\n]*--cache-dir[^\n]*--no-cache" said "${err}")
list(LENGTH said count)
if(NOT result EQUAL 1 OR NOT count EQUAL 1)
    message(FATAL_ERROR "exit ${result} with ${count} warnings about the cache folder, expected 1 and one:\n${err}")
endif()
if(err MATCHES "material cache")
    message(FATAL_ERROR "a warning for each material:\n${err}")
endif()
execute_process(COMMAND "${PRISMRT}" ${common} --cache-dir "${OUTPUT}/file/cache" --no-cache
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "--no-cache exited ${result}:\n${out}\n${err}")
endif()
