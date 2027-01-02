# --strict (docs/hydra_settings.md, "Strict mode"): a material that fails to load or a
# texture that is missing or unreadable ends the run with an error that names
# the material and the file, before any image is written. Without the flag the
# same scene renders without the texture, prints the diagnostic, writes its image
# and exits 0 (only a material that failed to load makes the CLI exit 1, see
# cli_expect_failed_materials.cmake). A scene with no failure exits 0 and renders
# the same image with and without the flag.
# -DPRISMRT=<exe> -DSCENE=<scene> -DCAMERA="<camera arguments>" -DOUTPUT=<png>
# -DEXPECT_MATERIAL=<text> -DEXPECT_FILE=<text>     (a failing scene)
# -DEXPECT_OK=1 -DCOMPARE=<prism_compare_images>     (a scene with no failure)
# -DSTRICT_ONLY=1 with EXPECT_MATERIAL and EXPECT_FILE: only --strict fails the scene (a dome or
# light texture that is missing, a UDIM family without tiles); the default run exits 0.
# -DEXPECT_PROBLEMS=<regex>: what the strict mode message counts (default: material problems).
separate_arguments(camera NATIVE_COMMAND "${CAMERA}")
set(common --scene "${SCENE}" ${camera} --width 32 --height 32 --spp 2 --adaptive-threshold 0 --device cpu
           --no-progress)
set(plain "${OUTPUT}.plain.png")
set(strict "${OUTPUT}.strict.png")
file(REMOVE "${plain}" "${strict}")

execute_process(COMMAND "${PRISMRT}" ${common} --output "${plain}"
    RESULT_VARIABLE plainResult OUTPUT_VARIABLE plainOut ERROR_VARIABLE plainErr)
if(EXPECT_OK)
    if(NOT plainResult EQUAL 0)
        message(FATAL_ERROR "the default run of a scene with no failure exited ${plainResult}:\n${plainOut}\n${plainErr}")
    endif()
    if(plainErr MATCHES "exit code is 1")
        message(FATAL_ERROR "a scene with no failure printed the failed-materials line:\n${plainErr}")
    endif()
elseif(STRICT_ONLY)
    # Something only strict mode counts (a dome or light texture that is missing, a UDIM
    # family without tiles): the default run renders around it as it always has.
    if(NOT plainResult EQUAL 0)
        message(FATAL_ERROR "the default run of a scene with only a strict-mode problem must exit 0, it exited ${plainResult}:
${plainOut}
${plainErr}")
    endif()
    if(plainErr MATCHES "exit code is 1")
        message(FATAL_ERROR "the default run printed the failed-materials line for a strict-mode-only problem:
${plainErr}")
    endif()
else()
    # A missing or unreadable texture is reported but is not a material that
    # failed to load: the image is written and the exit status stays 0.
    if(NOT plainResult EQUAL 0)
        message(FATAL_ERROR "the default run of a scene whose only problem is a texture must exit 0, it exited ${plainResult}:
${plainOut}
${plainErr}")
    endif()
    if(plainErr MATCHES "exit code is 1")
        message(FATAL_ERROR "the default run printed the failed-materials line for a texture problem:
${plainErr}")
    endif()
    string(FIND "${plainErr}" "${EXPECT_MATERIAL}" plainMaterialAt)
    if(plainMaterialAt EQUAL -1)
        message(FATAL_ERROR "the default run must still name the material '${EXPECT_MATERIAL}':\n${plainErr}")
    endif()
endif()
if(NOT EXISTS "${plain}")
    message(FATAL_ERROR "the default run wrote no image")
endif()

execute_process(COMMAND "${PRISMRT}" ${common} --strict --output "${strict}"
    RESULT_VARIABLE strictResult OUTPUT_VARIABLE strictOut ERROR_VARIABLE strictErr)
if(EXPECT_OK)
    if(NOT strictResult EQUAL 0 OR NOT EXISTS "${strict}")
        message(FATAL_ERROR "--strict failed a scene with no failure (${strictResult}):\n${strictOut}\n${strictErr}")
    endif()
    execute_process(COMMAND "${COMPARE}" "${plain}" "${strict}" --exact RESULT_VARIABLE same
        OUTPUT_VARIABLE compareOut ERROR_VARIABLE compareErr)
    if(NOT same EQUAL 0)
        message(FATAL_ERROR "--strict changed the image of a scene with no failure:\n${compareOut}\n${compareErr}")
    endif()
    return()
endif()
if(strictResult EQUAL 0)
    message(FATAL_ERROR "--strict exited 0 on a failing scene:\n${strictOut}\n${strictErr}")
endif()
if(EXISTS "${strict}")
    message(FATAL_ERROR "--strict wrote an image for a failing scene")
endif()
if(NOT EXPECT_PROBLEMS)
    set(EXPECT_PROBLEMS "material problem")
endif()
if(NOT strictErr MATCHES "strict mode: [0-9]+ ${EXPECT_PROBLEMS}")
    message(FATAL_ERROR "--strict gave no strict mode message:\n${strictErr}")
endif()
string(FIND "${strictErr}" "${EXPECT_MATERIAL}" materialAt)
string(FIND "${strictErr}" "${EXPECT_FILE}" fileAt)
if(materialAt EQUAL -1 OR fileAt EQUAL -1)
    message(FATAL_ERROR "the strict message must name the material '${EXPECT_MATERIAL}' and the file '${EXPECT_FILE}':\n${strictErr}")
endif()
