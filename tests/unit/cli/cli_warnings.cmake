# Renders that leave something out, or write something unexpected, say so and exit 0.
# -DPRISMRT=<exe> -DASSETS=<assets/scenes> -DTESTS=<tests> -DOUTPUT=<dir>
file(REMOVE_RECURSE "${OUTPUT}")
file(MAKE_DIRECTORY "${OUTPUT}")
set(common --camera /World/Camera --width 16 --height 16 --spp 1 --adaptive-threshold 0 --device cpu --no-progress
           --no-banner)

# warns(<case> <output> <text> <scene>): a render to the file prints the text, once.
# With the text empty, it prints no warning.
function(warns name output text scene)
    execute_process(COMMAND "${PRISMRT}" --scene "${scene}" ${common} --output "${OUTPUT}/${output}"
        RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT result EQUAL 0 OR NOT EXISTS "${OUTPUT}/${output}")
        message(SEND_ERROR "${name}: exit ${result}:\n${out}\n${err}")
    elseif(text STREQUAL "")
        if(NOT err STREQUAL "")
            message(SEND_ERROR "${name}: unexpected messages:\n${err}")
        endif()
    else()
        string(FIND "${err}" "${text}" first)
        string(FIND "${err}" "${text}" last REVERSE)
        if(first EQUAL -1 OR NOT first EQUAL last)
            message(SEND_ERROR "${name}: expected '${text}' once:\n${err}")
        endif()
    endif()
endfunction()

# Radiance files hold display colours.
warns(radiance image.hdr "image.hdr holds the display colours, clipped at 1" "${ASSETS}/QuadTest.usda")
warns(png image.png "" "${ASSETS}/QuadTest.usda")

# The missing texture of a rect light
warns(light_texture light.exr "could not resolve the texture './textures/missing_light.exr' of the light /World/PanelLight"
    "${TESTS}/strict/strict_light_texture_missing.usda")
