# Parity at the default sampling settings (docs/hydra_settings.md, "Adaptive
# sampling and time limit"). The other parity fixtures pin a fixed sample
# count (_prism_fixed_sampling); these keep adaptive sampling on at its
# default threshold and minimum samples, and bound the samples with SPP, each
# pixel's maximum under adaptive sampling. Both front ends render on the CPU;
# then the CLI renders on each GPU device against Hydra on the CPU (the
# *_vulkan and *_metal fixtures, labelled gpu). One scene per feature: a
# textured dome with a one-texel sun, emissive meshes, glass in water, a
# scattering medium and a textured emitter.
if(TARGET prism_hydra_render AND TARGET prism_compare_images)
    # <name>:<fixture>:<tolerance>:<mean tolerance>:<CPU>. Each pixel of
    # a device stops after its own number of samples, so the tolerances are
    # the noise between two seeds of one device at these settings (about 1.5
    # times its normalized RMSE and two to three times its mean difference).
    # The scattering medium's noise is large per pixel (NRMSE 0.31): its mean
    # is the check there. CPU "both" applies them to the CPU pair as well: the
    # loaders sample the emitters in another order (the mirrored_emitters fixture);
    # otherwise both front ends follow the same samples (the default
    # parity tolerance).
    set(_prism_default_sampling_scenes
        dome_sun:dome_sun:0.01:0.001:default
        emitters:mirrored_emitters:0.05:0.003:both
        glass:nested_glass_in_water:0.015:0.001:default
        sss:sss_glossy_cube:0.45:0.003:default
        textures:textured_emitter:0.01:0.0015:default)
    set(_prism_default_sampling_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_default_sampling_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_default_sampling_devices metal)
    endif()
    foreach(_device IN LISTS _prism_default_sampling_devices)
        foreach(_entry IN LISTS _prism_default_sampling_scenes)
            string(REPLACE ":" ";" _parts "${_entry}")
            list(GET _parts 0 _name)
            list(GET _parts 1 _scene)
            list(GET _parts 2 _tolerance)
            list(GET _parts 3 _mean_tolerance)
            list(GET _parts 4 _cpu)
            set(_tolerances TOLERANCE ${_tolerance} MEAN_TOLERANCE ${_mean_tolerance})
            set(_fixture default_sampling_${_name})
            set(_filter)
            if(NOT _device STREQUAL "cpu")
                set(_fixture default_sampling_${_name}_${_device})
                # The GPU devices filter textures with their hardware sampler
                # by default, which differs from the CPU's filter on purpose
                # (speed over parity); the reference filter is the CPU's
                # filter in software, so the textured scene compares the CPU's
                # lookups on every device.
                if(_name STREQUAL "textures")
                    set(_filter CLI_ARGS --gpu-texture-filter reference)
                endif()
            elseif(_cpu STREQUAL "default")
                set(_tolerances)
            endif()
            set(_dome)
            if(_name STREQUAL "emitters" OR _name STREQUAL "textures")
                set(_dome NO_DOME)
            endif()
            prism_add_parity_fixture(NAME ${_fixture} SCENE tests/hydra/fixtures/${_scene}.usda ADAPTIVE ${_dome}
                WIDTH 64 HEIGHT 64 SPP 256 CLI_DEVICE ${_device} ${_tolerances} ${_filter})
        endforeach()
    endforeach()

    # A data window reaching outside the frame (overscan): both front ends
    # render the part inside it.
    prism_add_parity_fixture(NAME render_overscan SCENE tests/hydra/fixtures/render_settings_overscan.usda
        PRODUCTS overscan_window.exr overscan_inside.exr ARGS --spp 16
        EXACT_LAYERS overscan_window.exr:Normal)

    # Light AOVs in a multi-part EXR (light_aovs.usda) with adaptive sampling
    # on: each pixel stops after the same samples in both front ends, so every
    # layer agrees as with a fixed sample count.
    set(_prism_adaptive_aov_layers)
    foreach(_layer Albedo Diffuse Specular Emission)
        list(APPEND _prism_adaptive_aov_layers light_aovs.exr:${_layer})
    endforeach()
    prism_add_parity_fixture(NAME light_aovs_adaptive SCENE tests/hydra/fixtures/light_aovs.usda ADAPTIVE
        ARGS --spp 256 PRODUCTS light_aovs.exr light_aovs_parts.exr LAYERS ${_prism_adaptive_aov_layers}
        EXACT_LAYERS light_aovs.exr:Position)

    # The default dome: a scene without lights is lit by it in both front ends
    # (the host's dome light in prism_hydra_render), and both render black
    # with --default-dome false.
    prism_add_parity_fixture(NAME default_dome SCENE tests/hydra/fixtures/default_dome_unlit.usda)
    add_test(NAME prism_parity_default_dome_lit
        COMMAND prism_compare_images "${prism_parity_default_dome_dir}/hydra/image.exr"
            --expect-mean 0 --mean-tolerance 1000 --min-peak 0.05)
    set_tests_properties(prism_parity_default_dome_lit PROPERTIES FIXTURES_REQUIRED prism_parity_default_dome)
    prism_add_parity_fixture(NAME default_dome_off SCENE tests/hydra/fixtures/default_dome_unlit.usda
        ARGS --default-dome false ALLOW_BLACK)
    foreach(_frontend IN ITEMS cli hydra)
        add_test(NAME prism_parity_default_dome_off_${_frontend}_black
            COMMAND prism_compare_images "${prism_parity_default_dome_off_dir}/${_frontend}/image.exr"
                --expect-mean 0 --mean-tolerance 0 --max-value 0)
        set_tests_properties(prism_parity_default_dome_off_${_frontend}_black PROPERTIES
            FIXTURES_REQUIRED prism_parity_default_dome_off)
    endforeach()

    # The default dome and emissive geometry. The host's dome light (usdview's,
    # in prism_hydra_render) is applied to every scene, whatever lights and
    # emitters the stage has: the user asked for it. The command line adds its
    # dome unasked, so it skips it for a scene with emissive geometry and says
    # which materials emit. Each render writes its own image; the images are
    # compared below, not matched, because the two front ends differ here by
    # design.
    set(_prism_dome_emitters_dir "${CMAKE_BINARY_DIR}/dome_emitters")
    function(prism_add_dome_emitters_render NAME SCENE FRONTEND OUTPUT)
        if(FRONTEND STREQUAL "cli")
            add_test(NAME prism_dome_emitters_${NAME}_${OUTPUT}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/${SCENE}" --camera /World/Camera
                    --width 64 --height 64 --spp 16 --device cpu ${_prism_fixed_sampling} --seed 0
                    ${ARGN} --output "${_prism_dome_emitters_dir}/${NAME}_${OUTPUT}.exr")
        else()
            add_test(NAME prism_dome_emitters_${NAME}_${OUTPUT}
                COMMAND prism_hydra_render "${CMAKE_CURRENT_SOURCE_DIR}/${SCENE}" /World/Camera
                    "${_prism_dome_emitters_dir}/${NAME}_${OUTPUT}.exr" 64 64 16 ${_prism_fixed_sampling} --seed 0
                    ${ARGN})
        endif()
        set_tests_properties(prism_dome_emitters_${NAME}_${OUTPUT} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
            FIXTURES_SETUP prism_dome_emitters_${NAME}_${OUTPUT})
    endfunction()
    function(prism_add_dome_emitters_check TEST FIXTURES)
        add_test(NAME prism_dome_emitters_${TEST} COMMAND prism_compare_images ${ARGN})
        set_tests_properties(prism_dome_emitters_${TEST} PROPERTIES FIXTURES_REQUIRED "${FIXTURES}")
    endfunction()

    # A few small emitters (status LEDs) and nothing else: lit by the host's
    # dome in Hydra, still dark on the command line, which warns.
    set(_small tests/hydra/fixtures/default_dome_small_emitter.usda)
    prism_add_dome_emitters_render(small ${_small} hydra hydra)
    prism_add_dome_emitters_render(small ${_small} cli cli)
    set_tests_properties(prism_dome_emitters_small_cli PROPERTIES
        PASS_REGULAR_EXPRESSION "the scene has emissive materials \\('/World/Looks/Led'\\), so USD's default dome is not added")
    prism_add_dome_emitters_check(small_hydra_lit prism_dome_emitters_small_hydra
        "${_prism_dome_emitters_dir}/small_hydra.exr" --expect-mean 0 --mean-tolerance 1000
        --max-dark-fraction 0.02 0.05)
    prism_add_dome_emitters_check(small_cli_dark prism_dome_emitters_small_cli
        "${_prism_dome_emitters_dir}/small_cli.exr" --expect-mean 0 --mean-tolerance 0.02)

    # Large emissive geometry: the host's dome is applied (the image differs
    # from the one without it); without the dome, Hydra and the command line
    # match, and the command line is the same with its dome on or off.
    set(_large tests/hydra/fixtures/emissive.usda)
    prism_add_dome_emitters_render(large ${_large} hydra hydra_on)
    prism_add_dome_emitters_render(large ${_large} hydra hydra_off --default-dome false)
    prism_add_dome_emitters_render(large ${_large} cli cli_on)
    prism_add_dome_emitters_render(large ${_large} cli cli_off --default-dome false)
    add_test(NAME prism_dome_emitters_large_dome_applied
        COMMAND ${CMAKE_COMMAND} -DCOMPARE=$<TARGET_FILE:prism_compare_images>
            -DREFERENCE=${_prism_dome_emitters_dir}/large_hydra_off.exr
            -DACTUAL=${_prism_dome_emitters_dir}/large_hydra_on.exr -DTOLERANCE=0.05
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/expect_compare_failure.cmake)
    set_tests_properties(prism_dome_emitters_large_dome_applied PROPERTIES
        FIXTURES_REQUIRED "prism_dome_emitters_large_hydra_on;prism_dome_emitters_large_hydra_off")
    prism_add_dome_emitters_check(large_hydra_off_matches_cli
        "prism_dome_emitters_large_hydra_off;prism_dome_emitters_large_cli_on"
        "${_prism_dome_emitters_dir}/large_cli_on.exr" "${_prism_dome_emitters_dir}/large_hydra_off.exr"
        --tolerance 0.01 --mean-tolerance 0.01)
    prism_add_dome_emitters_check(large_cli_unchanged
        "prism_dome_emitters_large_cli_on;prism_dome_emitters_large_cli_off"
        "${_prism_dome_emitters_dir}/large_cli_on.exr" "${_prism_dome_emitters_dir}/large_cli_off.exr" --exact)

    # A stage with UsdLux lights: the host's dome adds to them in Hydra (the
    # image differs from the one without it); without the dome, Hydra and the
    # command line match, and the command line leaves a lit stage alone with its
    # dome on or off.
    set(_lit tests/hydra/fixtures/lights.usda)
    prism_add_dome_emitters_render(lit ${_lit} hydra hydra_on)
    prism_add_dome_emitters_render(lit ${_lit} hydra hydra_off --default-dome false)
    prism_add_dome_emitters_render(lit ${_lit} cli cli_on)
    prism_add_dome_emitters_render(lit ${_lit} cli cli_off --default-dome false)
    add_test(NAME prism_dome_emitters_lit_dome_applied
        COMMAND ${CMAKE_COMMAND} -DCOMPARE=$<TARGET_FILE:prism_compare_images>
            -DREFERENCE=${_prism_dome_emitters_dir}/lit_hydra_off.exr
            -DACTUAL=${_prism_dome_emitters_dir}/lit_hydra_on.exr -DTOLERANCE=0.05
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/expect_compare_failure.cmake)
    set_tests_properties(prism_dome_emitters_lit_dome_applied PROPERTIES
        FIXTURES_REQUIRED "prism_dome_emitters_lit_hydra_on;prism_dome_emitters_lit_hydra_off")
    prism_add_dome_emitters_check(lit_hydra_off_matches_cli
        "prism_dome_emitters_lit_hydra_off;prism_dome_emitters_lit_cli_on"
        "${_prism_dome_emitters_dir}/lit_cli_on.exr" "${_prism_dome_emitters_dir}/lit_hydra_off.exr"
        --tolerance 0.01 --mean-tolerance 0.01)
    prism_add_dome_emitters_check(lit_cli_unchanged
        "prism_dome_emitters_lit_cli_on;prism_dome_emitters_lit_cli_off"
        "${_prism_dome_emitters_dir}/lit_cli_on.exr" "${_prism_dome_emitters_dir}/lit_cli_off.exr" --exact)
endif()

# The SDK's public API against the CLI: prism_sdk_package_test renders
# CornellBox through an installed SDK (tests/sdk_package/render.cpp); the CLI
# renders it with the same camera, size, samples and seed; the two match
# exactly.
if(TEST prism_sdk_package_test AND TARGET prism_compare_images)
    set(_prism_sdk_render_dir "${CMAKE_BINARY_DIR}/sdk_render")
    set_tests_properties(prism_sdk_package_test PROPERTIES FIXTURES_SETUP prism_sdk_render
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu;PRISM_CACHE_DIR=${_prism_sdk_render_dir}/cache_sdk")
    add_test(NAME prism_sdk_render_cli
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda" --camera /World/Camera
            --width 64 --height 64 --spp 16 ${_prism_fixed_sampling} --seed 1 --denoise none --device cpu --no-progress
            --output "${_prism_sdk_render_dir}/cli.exr")
    set_tests_properties(prism_sdk_render_cli PROPERTIES FIXTURES_SETUP prism_sdk_render
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu;PRISM_CACHE_DIR=${_prism_sdk_render_dir}/cache_cli")
    add_test(NAME prism_sdk_render_match
        COMMAND prism_compare_images "${_prism_sdk_render_dir}/cli.exr" "${_prism_sdk_render_dir}/sdk.exr" --exact)
    set_tests_properties(prism_sdk_render_match PROPERTIES FIXTURES_REQUIRED prism_sdk_render)
endif()

# The delegate on each GPU device against the CLI on the same device: one
# fixture per feature class, at a fixed sample count. Both front ends run the
# device's kernels with the same seed, so they draw the same samples (the
# loaders order the emitters differently: noise). The tolerances are the
# noise between two seeds of the CLI on the device (about 1.5 times its
# normalized RMSE and three times its mean difference); the scattering
# medium's noise is large per pixel, its mean is the check there. The world
# position layer is compared exactly, as on the CPU.
if(TARGET prism_hydra_render AND TARGET prism_compare_images)
    # <name>:<fixture>:<tolerance>:<mean tolerance>[:<width>x<height>]
    set(_prism_hydra_gpu_scenes
        dome_sun:dome_sun:0.035:0.0015
        emitters:mirrored_emitters:0.12:0.01:96x64
        glass:nested_glass_in_water:0.03:0.001
        sss:sss_glossy_cube:0.85:0.03
        textures:textured_emitter:0.025:0.001
        instances:instance_primvars:0.0065:0.001
        motion:motion_transform:0.035:0.001)
    set(_prism_hydra_gpu_devices)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_hydra_gpu_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_hydra_gpu_devices metal)
    endif()
    foreach(_device IN LISTS _prism_hydra_gpu_devices)
        foreach(_entry IN LISTS _prism_hydra_gpu_scenes)
            string(REPLACE ":" ";" _parts "${_entry}")
            list(GET _parts 0 _name)
            list(GET _parts 1 _scene)
            list(GET _parts 2 _tolerance)
            list(GET _parts 3 _mean_tolerance)
            set(_size WIDTH 64 HEIGHT 64)
            list(LENGTH _parts _count)
            if(_count GREATER 4)
                list(GET _parts 4 _dimensions)
                string(REPLACE "x" ";" _dimensions "${_dimensions}")
                list(GET _dimensions 0 _width)
                list(GET _dimensions 1 _height)
                set(_size WIDTH ${_width} HEIGHT ${_height})
            endif()
            set(_args)
            if(_name STREQUAL "motion")
                set(_args ARGS --time 1)
            endif()
            set(_dome)
            if(_name STREQUAL "emitters" OR _name STREQUAL "textures")
                set(_dome NO_DOME)
            endif()
            prism_add_parity_fixture(NAME hydra_gpu_${_name}_${_device} SCENE tests/hydra/fixtures/${_scene}.usda ${_dome}
                ${_size} SPP 64 TOLERANCE ${_tolerance} MEAN_TOLERANCE ${_mean_tolerance}
                CLI_DEVICE ${_device} HYDRA_DEVICE ${_device} ${_args})
        endforeach()
        # Light AOVs in a multi-part EXR: each layer, within the noisiest
        # layers' bounds (diffuse NRMSE, specular mean).
        set(_layers)
        foreach(_layer Albedo Diffuse Specular Emission)
            list(APPEND _layers light_aovs.exr:${_layer})
        endforeach()
        prism_add_parity_fixture(NAME hydra_gpu_aovs_${_device} SCENE tests/hydra/fixtures/light_aovs.usda
            PRODUCTS light_aovs.exr light_aovs_parts.exr LAYERS ${_layers} EXACT_LAYERS light_aovs.exr:Position
            TOLERANCE 0.22 MEAN_TOLERANCE 0.02 CLI_DEVICE ${_device} HYDRA_DEVICE ${_device})
    endforeach()
endif()
