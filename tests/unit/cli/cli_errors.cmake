# Command lines that cannot be rendered end with exit status 1, no image and a message that names
# the option, its value and what is possible, before the scene loads.
# -DPRISMRT=<exe> -DASSETS=<assets/scenes> -DTESTS=<tests> -DOUTPUT=<dir>
unset(ENV{OCIO})
file(REMOVE_RECURSE "${OUTPUT}")
file(MAKE_DIRECTORY "${OUTPUT}/folder.png")
file(WRITE "${OUTPUT}/file" "not a folder")
set(quad --scene "${ASSETS}/QuadTest.usda")
set(camera --camera /World/Camera)
set(common --width 16 --height 16 --spp 1 --adaptive-threshold 0 --device cpu --no-progress --no-banner)

# fails(<case> <text> <arguments>...): the error has the text, and nothing was loaded.
function(fails name text)
    execute_process(COMMAND "${PRISMRT}" ${common} ${ARGN}
        WORKING_DIRECTORY "${OUTPUT}" RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    string(FIND "${err}" "${text}" at)
    if(NOT result EQUAL 1 OR at EQUAL -1)
        message(SEND_ERROR "${name}: exit ${result}, expected 1 and '${text}':\n${err}")
    endif()
    if(out MATCHES "Finished processing|Rendered")
        message(SEND_ERROR "${name}: the scene was loaded before the error:\n${out}")
    endif()
endfunction()

# --output
fails(output_extension "Cannot write image x.xyz: '.xyz' is not an image format it can write (formats: exr, png, jpg"
    ${quad} ${camera} --output x.xyz)
fails(output_no_extension "Cannot write image noext: the name has no extension (formats: exr, png, jpg"
    ${quad} ${camera} --output noext)
fails(output_folder "Cannot write image folder.png: it is a folder" ${quad} ${camera} --output folder.png)
fails(output_below_file "file is not a folder" ${quad} ${camera} --output file/x.png)
if(UNIX)
    file(MAKE_DIRECTORY "${OUTPUT}/locked")
    file(CHMOD "${OUTPUT}/locked" PERMISSIONS OWNER_READ OWNER_EXECUTE)
    # The superuser writes there anyway.
    execute_process(COMMAND id -u OUTPUT_VARIABLE user OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT user EQUAL 0)
        fails(output_locked "locked cannot be written" ${quad} ${camera} --output locked/new/x.png)
    endif()
endif()

# No camera, and an unknown option without a value after it
fails(no_scene "--scene FILE or --material FILE is required" --output x.png)
fails(no_camera_usd "The scene names no camera to render (its cameras: /World/Camera). Give --camera with a camera of the file, --camera-position"
    --scene "${TESTS}/strict/strict_ok.usda")
fails(no_camera_gltf "--camera-position x,y,z with --camera-target x,y,z, or --backdrop light"
    --scene "${TESTS}/gltf/textured.gltf")
fails(no_camera_obj "names no camera to render" --scene "${TESTS}/obj/textured.obj")
fails(unknown_option_last "Unknown option: --sppp" ${quad} ${camera} --sppp)
fails(missing_value "Missing value for --spp" ${quad} ${camera} --spp)
fails(missing_value_cache "Missing value for --cache-dir" ${quad} ${camera} --cache-dir)

# Values that an option cannot take
fails(not_a_number "--exposure takes a number: abc" ${quad} ${camera} --exposure abc)
fails(not_whole "--max-depth takes a whole number: abc" ${quad} ${camera} --max-depth abc)
fails(option_as_value "--seed takes a whole number, at least 0: --no-banner" ${quad} ${camera} --seed --no-banner)
fails(time_code "--time takes a number: now" ${quad} ${camera} --time now)
fails(triple "--camera-position takes three numbers x,y,z: 1,2" ${quad} --camera-position 1,2)
fails(triple_number "--env-color takes a number: red" ${quad} ${camera} --env-color 1,red,1)
fails(no_samples "--spp must be at least 1: 0" ${quad} ${camera} --spp 0)
fails(negative_clamp "--max-direct-radiance must be at least 0: -2" ${quad} ${camera} --max-direct-radiance -2)
fails(field_of_view "--vfov must be above 0" ${quad} --camera-position 0,0,4 --camera-target 0,0,0 --vfov 0)

# Cameras
fails(wrong_camera "The scene has no camera /World/Cam (its cameras: /World/Camera)" ${quad} --camera /World/Cam)
fails(looking_down "give another one, such as --camera-up 0,0,-1"
    ${quad} --camera-position 0,4,0 --camera-target 0,0,0)
fails(looking_along_z "give another one, such as --camera-up 0,1,0"
    ${quad} --camera-position 0,0,4 --camera-target 0,0,0 --camera-up 0,0,1)
fails(no_camera_path "--camera takes a prim path: my camera (its cameras: /World/Camera)" ${quad} --camera "my camera")

# A display or view that the config lacks
fails(wrong_view "--view: the display 'sRGB - Display' has no view 'Nope'" ${quad} ${camera} --view Nope)
fails(wrong_display "--display: the OpenColorIO config has no display 'Nope'" ${quad} ${camera} --display Nope)
