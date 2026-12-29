# Renders that leave something out, or write something unexpected, say so and exit 0.
# -DPRISMRT=<exe> -DASSETS=<assets/scenes> -DTESTS=<tests> -DOUTPUT=<dir>
file(REMOVE_RECURSE "${OUTPUT}")
file(MAKE_DIRECTORY "${OUTPUT}")
set(common --camera /World/Camera --width 16 --height 16 --spp 1 --adaptive-threshold 0 --device cpu --no-progress
           --no-banner)

# warns(<case> <output> <text> <scene>): a render to the file prints the text, once.
# With the text empty, it does not warn about the values of the file.
function(warns name output text scene)
    execute_process(COMMAND "${PRISMRT}" --scene "${scene}" ${common} --output "${OUTPUT}/${output}"
        RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT result EQUAL 0 OR NOT EXISTS "${OUTPUT}/${output}")
        message(SEND_ERROR "${name}: exit ${result}:\n${out}\n${err}")
    elseif(text STREQUAL "")
        if(err MATCHES "display colours")
            message(SEND_ERROR "${name}: unexpected message:\n${err}")
        endif()
    else()
        string(FIND "${err}" "${text}" first)
        string(FIND "${err}" "${text}" last REVERSE)
        if(first EQUAL -1 OR NOT first EQUAL last)
            message(SEND_ERROR "${name}: expected '${text}' once:\n${err}")
        elseif(err MATCHES "secondary thread|at line [0-9]")
            message(SEND_ERROR "${name}: names a source line of the program:\n${err}")
        endif()
    endif()
endfunction()

# Radiance files hold display colours.
warns(radiance image.hdr "image.hdr holds the display colours, clipped at 1" "${ASSETS}/QuadTest.usda")
warns(png image.png "" "${ASSETS}/QuadTest.usda")

# The missing texture of a rect light
warns(light_texture light.exr "could not resolve the texture './textures/missing_light.exr' of the light /World/PanelLight"
    "${TESTS}/strict/strict_light_texture_missing.usda")

# A material's warnings name the material, not the source file of the program.
warns(material_texture texture.exr "PrismRT: Could not resolve texture" "${TESTS}/strict/strict_texture_missing.usda")

# The summary counts the materials that still compile.
execute_process(COMMAND "${PRISMRT}" --scene "${ASSETS}/CornellBox.usda" ${common} --output "${OUTPUT}/count.exr"
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT result EQUAL 0 OR NOT out MATCHES "Total materials: [1-9]")
    message(SEND_ERROR "the summary does not count the materials: exit ${result}:\n${out}\n${err}")
endif()
