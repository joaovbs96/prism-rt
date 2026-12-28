# A stage whose only geometry is curves that cannot be drawn stops the CLI, with --strict and
# without: the messages name the prim and the reason, and no image is written.
# -DPRISMRT=<exe> -DSCENE=<usda> -DOUTPUT=<exr>
foreach(strict "" --strict)
    file(REMOVE "${OUTPUT}")
    execute_process(
        COMMAND "${PRISMRT}" --scene "${SCENE}" --camera /World/Camera --width 16 --height 16 --spp 1
                --adaptive-threshold 0 --denoise none --device cpu ${strict} --output "${OUTPUT}"
        RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(result EQUAL 0 OR EXISTS "${OUTPUT}" OR NOT err MATCHES "Scene contains no renderable geometry")
        message(FATAL_ERROR "a scene of refused curves must stop the CLI (${result}):\n${out}\n${err}")
    endif()
    if(NOT err MATCHES "curves </World/Refused> are skipped: [^\n]*invalid vertex count \\(3\\)")
        message(FATAL_ERROR "the message must name the prim and the reason:\n${err}")
    endif()
endforeach()
