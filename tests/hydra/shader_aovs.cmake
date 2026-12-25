# Writes the command line's --material-aov layers and runs shader_aov_test.cpp on them.
# -DPRISMRT=<exe> -DTEST=<prism_hydra_shader_aov_test> -DDEVICE=<cpu|vulkan|metal>
# -DSCENE=<material_aovs.usda> -DOUTPUT=<prefix>
file(REMOVE "${OUTPUT}.exr")
execute_process(COMMAND "${PRISMRT}" --scene "${SCENE}" --camera /World/Camera --width 20 --height 8 --spp 1
        --adaptive-threshold 0 --device "${DEVICE}" --no-progress --material-aov base_color
        --material-aov specular_roughness --material-aov half=NG/Mul/in2 --output "${OUTPUT}.exr"
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "the command line's render exited ${result}:\n${out}\n${err}")
endif()
execute_process(COMMAND "${TEST}" "${DEVICE}" "${SCENE}" "${OUTPUT}.exr" RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "the Hydra test exited ${result}")
endif()
