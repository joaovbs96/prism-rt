# Render tests through the CLI and prism_hydra_render: texture streaming,
# colour management and the CLI-vs-Hydra parity fixtures.
# Included from the top-level CMakeLists.txt, in its scope.

# Textures prepared during the render: a textured plane rendered from an empty
# cache and again from the warm cache is the same image, and the image with
# texture streaming off is within the comparison's 1%.
if(TARGET prism_hydra_render AND TARGET prism_compare_images)
    set(_prism_streaming "${CMAKE_BINARY_DIR}/hydra/streaming")
    add_test(NAME prism_hydra_streaming_fixture
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/make_streaming_fixture.py"
            "${_prism_streaming}")
    add_test(NAME prism_hydra_streaming_clear_cache
        COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_prism_streaming}/cache")
    set_tests_properties(prism_hydra_streaming_fixture prism_hydra_streaming_clear_cache PROPERTIES
        FIXTURES_SETUP prism_streaming_fixture)
    set(_prism_streaming_env ${_prism_test_environment} "PRISM_CACHE_DIR=${_prism_streaming}/cache")
    add_test(NAME prism_hydra_streaming_cold
        COMMAND prism_hydra_render "${_prism_streaming}/streaming.usda" /World/Camera
            "${_prism_streaming}/cold.exr" 160 120 16 ${_prism_fixed_sampling})
    add_test(NAME prism_hydra_streaming_warm
        COMMAND prism_hydra_render "${_prism_streaming}/streaming.usda" /World/Camera
            "${_prism_streaming}/warm.exr" 160 120 16 ${_prism_fixed_sampling})
    add_test(NAME prism_hydra_streaming_whole
        COMMAND prism_hydra_render "${_prism_streaming}/streaming.usda" /World/Camera
            "${_prism_streaming}/whole.exr" 160 120 16 --no-texture-streaming ${_prism_fixed_sampling})
    set_tests_properties(prism_hydra_streaming_cold PROPERTIES
        ENVIRONMENT "${_prism_streaming_env}" FIXTURES_REQUIRED prism_streaming_fixture
        FIXTURES_SETUP prism_streaming_renders)
    set_tests_properties(prism_hydra_streaming_warm PROPERTIES
        ENVIRONMENT "${_prism_streaming_env}"
        DEPENDS prism_hydra_streaming_cold FIXTURES_SETUP prism_streaming_renders)
    set_tests_properties(prism_hydra_streaming_whole PROPERTIES
        ENVIRONMENT "${_prism_streaming_env};PRISM_GPU_TEXTURE_BUDGET_MIB=9000"
        DEPENDS prism_hydra_streaming_warm FIXTURES_SETUP prism_streaming_renders)
    add_test(NAME prism_hydra_streaming_cold_matches_whole
        COMMAND prism_compare_images "${_prism_streaming}/whole.exr" "${_prism_streaming}/cold.exr")
    add_test(NAME prism_hydra_streaming_warm_matches_whole
        COMMAND prism_compare_images "${_prism_streaming}/whole.exr" "${_prism_streaming}/warm.exr")
    add_test(NAME prism_hydra_streaming_cold_matches_warm
        COMMAND prism_compare_images "${_prism_streaming}/warm.exr" "${_prism_streaming}/cold.exr" --exact)
    set_tests_properties(prism_hydra_streaming_cold_matches_whole prism_hydra_streaming_warm_matches_whole
        prism_hydra_streaming_cold_matches_warm PROPERTIES FIXTURES_REQUIRED prism_streaming_renders)

    # A texture that does not fit the budget (85 of 64 MiB) is loaded at the levels
    # its camera needs, and the image is that of the whole texture.
    set(_prism_plan_devices)
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_plan_devices metal)
    endif()
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_plan_devices vulkan)
    endif()
    if(_prism_plan_devices)
        set(_prism_plan "${CMAKE_BINARY_DIR}/hydra/texture_plan")
        add_test(NAME prism_hydra_texture_plan_fixture
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/make_streaming_fixture.py"
                "${_prism_plan}" 4)
        set_tests_properties(prism_hydra_texture_plan_fixture PROPERTIES FIXTURES_SETUP prism_texture_plan_fixture)
    endif()
    foreach(_device IN LISTS _prism_plan_devices)
        foreach(_run planned whole)
            if(_run STREQUAL planned)
                set(_budget 64)
                set(_unexpected 0)
            else()
                set(_budget 9000)
                set(_unexpected 1)
            endif()
            add_test(NAME prism_hydra_texture_plan_${_device}_${_run}
                COMMAND prism_hydra_render "${_prism_plan}/streaming.usda" /World/Camera
                    "${_prism_plan}/${_device}_${_run}.exr" 160 120 16 ${_prism_fixed_sampling})
            add_test(NAME prism_hydra_texture_plan_${_device}_swatch_${_run}
                COMMAND prism_hydra_render "${_prism_plan}/streaming_swatch.usda" /World/Camera
                    "${_prism_plan}/${_device}_swatch_${_run}.exr" 160 120 16 ${_prism_fixed_sampling})
            set_tests_properties(prism_hydra_texture_plan_${_device}_${_run}
                prism_hydra_texture_plan_${_device}_swatch_${_run} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${_device};PRISM_CACHE_DIR=${_prism_plan}/cache;PRISM_GPU_TEXTURE_BUDGET_MIB=${_budget}"
                FAIL_REGULAR_EXPRESSION "Render stat prismTextureStreaming: ${_unexpected}|Render stat prismDevice: cpu \\("
                FIXTURES_REQUIRED prism_texture_plan_fixture FIXTURES_SETUP prism_texture_plan_${_device}_renders)
        endforeach()
        set_tests_properties(prism_hydra_texture_plan_${_device}_whole PROPERTIES
            DEPENDS prism_hydra_texture_plan_${_device}_planned)
        add_test(NAME prism_hydra_texture_plan_${_device}_matches_whole
            COMMAND prism_compare_images "${_prism_plan}/${_device}_whole.exr" "${_prism_plan}/${_device}_planned.exr")
        # The swatch shows one texel of a second texture at any distance.
        add_test(NAME prism_hydra_texture_plan_${_device}_swatch_matches_whole
            COMMAND prism_compare_images "${_prism_plan}/${_device}_swatch_whole.exr"
                "${_prism_plan}/${_device}_swatch_planned.exr")
        set_tests_properties(prism_hydra_texture_plan_${_device}_matches_whole
            prism_hydra_texture_plan_${_device}_swatch_matches_whole PROPERTIES
            FIXTURES_REQUIRED prism_texture_plan_${_device}_renders)
    endforeach()

    # An offline Hydra render is deterministic while the GPU prepares: the
    # same streamed-texture render twice, each from an empty cache (kernel,
    # materials and textures prepared during the run), with the CPU preview
    # allowed at once, gives the same image. prism_hydra_render waits for the
    # GPU (textureStreamingPrepass), so it never previews: both renders run on
    # the GPU alone. The CPU device's pair is the same check without preparation.
    set(_prism_determinism "${CMAKE_BINARY_DIR}/hydra/determinism")
    add_test(NAME prism_hydra_determinism_fixture
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/make_streaming_fixture.py"
            "${_prism_determinism}")
    set_tests_properties(prism_hydra_determinism_fixture PROPERTIES FIXTURES_SETUP prism_determinism_fixture)
    set(_prism_determinism_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(PREPEND _prism_determinism_devices vulkan)
    endif()
    foreach(_device IN LISTS _prism_determinism_devices)
        set(_dir "${_prism_determinism}/${_device}")
        foreach(_run a b)
            add_test(NAME prism_hydra_determinism_${_device}_clear_${_run}
                COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_dir}/cache_${_run}")
            add_test(NAME prism_hydra_determinism_${_device}_render_${_run}
                COMMAND prism_hydra_render "${_prism_determinism}/streaming.usda" /World/Camera
                    "${_dir}/${_run}.exr" 160 120 16 ${_prism_fixed_sampling})
            set_tests_properties(prism_hydra_determinism_${_device}_clear_${_run} PROPERTIES
                FIXTURES_SETUP prism_determinism_${_device})
            # Not a preview: no CPU pass of the GPU render, and the GPU drew it.
            set_tests_properties(prism_hydra_determinism_${_device}_render_${_run} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${_device};PRISM_CACHE_DIR=${_dir}/cache_${_run};PRISM_GPU_PREPARATION_PREVIEW=1;PRISM_GPU_PREPARATION_PREVIEW_DELAY_MS=0"
                FAIL_REGULAR_EXPRESSION "Render stat (gpuPreviewPasses|gpuPreviewHandovers): [1-9]|Render stat prismDevice: cpu \\("
                DEPENDS prism_hydra_determinism_${_device}_clear_${_run}
                FIXTURES_REQUIRED "prism_determinism_fixture;prism_determinism_${_device}"
                FIXTURES_SETUP prism_determinism_${_device}_renders)
        endforeach()
        set_tests_properties(prism_hydra_determinism_${_device}_render_b PROPERTIES
            DEPENDS "prism_hydra_determinism_${_device}_clear_b;prism_hydra_determinism_${_device}_render_a")
        add_test(NAME prism_hydra_determinism_${_device}_test
            COMMAND prism_compare_images "${_dir}/a.exr" "${_dir}/b.exr" --exact)
        set_tests_properties(prism_hydra_determinism_${_device}_test PROPERTIES
            FIXTURES_REQUIRED prism_determinism_${_device}_renders)
    endforeach()
endif()

# Colour management (docs/color_management.md), on the CPU device:
# - each tagged colour of the colour fixture reaches the image converted into
#   the working space exactly once, through both loaders and both working
#   spaces, and the loaders agree;
# - an 8-bit output is the linear output through the view, applied once;
# - linear Rec.709 with the gamma 2.2 view reproduces images stored from the
#   renderer before colour management (tests/hydra/fixtures/legacy_rec709,
#   bit-identical on the machine that made them; regenerate them with the
#   options below only for intended image changes).
if(TARGET prism_hydra_render AND TARGET prism_compare_images AND TARGET prism_color_management_test)
    set(_prism_color "${CMAKE_BINARY_DIR}/color")
    file(MAKE_DIRECTORY "${_prism_color}")
    set(_prism_color_fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/color_management.usda")
    set(_prism_color_env ${_prism_test_environment} "PRISM_DEVICE=cpu"
        "PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache")
    # Both loaders render the colour fixture (the parity harness, which also
    # compares them); each checks its patches.
    foreach(_space acescg lin_rec709)
        prism_add_parity_fixture(NAME color_${_space} SCENE tests/hydra/fixtures/color_management.usda
            WIDTH 128 HEIGHT 64 SPP 4 ARGS --max-depth 1 --working-space ${_space})
        foreach(_loader cli hydra)
            add_test(NAME prism_color_${_loader}_${_space}_patches
                COMMAND prism_color_management_test --check-patches
                    "${prism_parity_color_${_space}_dir}/${_loader}/image.exr" ${_space})
            set_tests_properties(prism_color_${_loader}_${_space}_patches PROPERTIES
                ENVIRONMENT "${_prism_color_env}" FIXTURES_REQUIRED prism_parity_color_${_space})
        endforeach()
    endforeach()
    # The output space and the exposure (docs/color_management.md): the CLI
    # converts its EXR to the output space and tags it, as the delegate
    # converts its colour AOV; both scale the colour by 2^exposure.
    prism_add_parity_fixture(NAME color_output_space SCENE tests/hydra/fixtures/color_management.usda
        WIDTH 128 HEIGHT 64 SPP 4 ARGS --max-depth 1 --working-space acescg --output-space lin_rec709)
    add_test(NAME prism_color_output_space_cli_tag
        COMMAND prism_color_management_test --check-exr-space
            "${prism_parity_color_output_space_dir}/cli/image.exr" lin_rec709_scene)
    set_tests_properties(prism_color_output_space_cli_tag PROPERTIES
        ENVIRONMENT "${_prism_color_env}" FIXTURES_REQUIRED prism_parity_color_output_space)
    prism_add_parity_fixture(NAME exposure SCENE tests/hydra/fixtures/color_management.usda
        WIDTH 128 HEIGHT 64 SPP 4 ARGS --max-depth 1 --exposure 1.5)
    prism_add_parity_fixture(NAME exposure_base SCENE tests/hydra/fixtures/color_management.usda
        WIDTH 128 HEIGHT 64 SPP 4 ARGS --max-depth 1)
    foreach(_loader cli hydra)
        add_test(NAME prism_exposure_${_loader}_scale
            COMMAND prism_color_management_test --check-scale
                "${prism_parity_exposure_base_dir}/${_loader}/image.exr"
                "${prism_parity_exposure_dir}/${_loader}/image.exr" 2.8284271)
        set_tests_properties(prism_exposure_${_loader}_scale PROPERTIES
            ENVIRONMENT "${_prism_color_env}" FIXTURES_REQUIRED "prism_parity_exposure;prism_parity_exposure_base")
    endforeach()
    # Untagged colours of every kind (src/color/untagged_color.h): both loaders
    # read each as the untagged colour policy does, in each working space:
    # linear Rec.709 by default; --untagged-colors working reads material and
    # display colours as working-space values, as before the policy changed.
    foreach(_case acescg lin_rec709 working_acescg)
        set(_space ${_case})
        set(_policy lin_rec709)
        if(_case STREQUAL "working_acescg")
            set(_space acescg)
            set(_policy working)
        endif()
        prism_add_parity_fixture(NAME untagged_colors_${_case} SCENE tests/hydra/fixtures/untagged_colors.usda
            WIDTH 128 HEIGHT 64 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.005
            ARGS --max-depth 2 --working-space ${_space} --untagged-colors ${_policy})
        foreach(_loader cli hydra)
            add_test(NAME prism_untagged_colors_${_loader}_${_case}
                COMMAND prism_color_management_test --check-untagged
                    "${prism_parity_untagged_colors_${_case}_dir}/${_loader}/image.exr" ${_space} ${_policy})
            set_tests_properties(prism_untagged_colors_${_loader}_${_case} PROPERTIES
                ENVIRONMENT "${_prism_color_env}" FIXTURES_REQUIRED prism_parity_untagged_colors_${_case})
        endforeach()
    endforeach()
    # Tags against the untagged colour policy (tests/hydra/fixtures/
    # untagged_tags.usda): MaterialX and UsdPreviewSurface colours with and
    # without colorSpace metadata and UsdColorSpaceAPI inheritance,
    # UsdUVTexture's sourceColorSpace (raw, sRGB, auto, none, a 16-bit file),
    # constant and vertex displayColor; both loaders, both policies, ACEScg.
    foreach(_policy lin_rec709 working)
        prism_add_parity_fixture(NAME untagged_tags_${_policy} SCENE tests/hydra/fixtures/untagged_tags.usda
            WIDTH 160 HEIGHT 128 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.005
            ARGS --max-depth 2 --working-space acescg --untagged-colors ${_policy})
        foreach(_loader cli hydra)
            add_test(NAME prism_untagged_tags_${_loader}_${_policy}
                COMMAND prism_color_management_test --check-tags
                    "${prism_parity_untagged_tags_${_policy}_dir}/${_loader}/image.exr" ${_policy})
            set_tests_properties(prism_untagged_tags_${_loader}_${_policy} PROPERTIES
                ENVIRONMENT "${_prism_color_env}" FIXTURES_REQUIRED prism_parity_untagged_tags_${_policy})
        endforeach()
    endforeach()
    add_test(NAME prism_standard_color_matrices COMMAND prism_color_management_test --check-standard-matrices)
    set_tests_properties(prism_standard_color_matrices PROPERTIES ENVIRONMENT "${_prism_color_env}")
    # An unknown colour-space tag is reported once per input, by name.
    add_test(NAME prism_standard_color_tags_unknown_warning
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/standard_color_tags.usda"
            --camera /World/Camera --width 16 --height 16 --spp 1 --device cpu --output "${_prism_color}/unknown_tag.exr")
    set_tests_properties(prism_standard_color_tags_unknown_warning PROPERTIES
        ENVIRONMENT "${_prism_color_env}"
        PASS_REGULAR_EXPRESSION "WARNING: unknown colour space 'no_such_space' on")
    # Colours tagged lin_rec2020, lin_p3d65 and lin_ap0 (tests/hydra/fixtures/
    # standard_color_tags.usda): MaterialX and UsdPreviewSurface, both loaders,
    # each checked against published matrices, in linear Rec.709.
    prism_add_parity_fixture(NAME standard_color_tags SCENE tests/hydra/fixtures/standard_color_tags.usda NO_DOME
        WIDTH 160 HEIGHT 128 SPP 16 TOLERANCE 0.05 MEAN_TOLERANCE 0.005
        ARGS --max-depth 1 --working-space lin_rec709)
    foreach(_loader cli hydra)
        add_test(NAME prism_standard_color_tags_${_loader}
            COMMAND prism_color_management_test --check-standard-tags
                "${prism_parity_standard_color_tags_dir}/${_loader}/image.exr")
        set_tests_properties(prism_standard_color_tags_${_loader} PROPERTIES
            ENVIRONMENT "${_prism_color_env}" FIXTURES_REQUIRED prism_parity_standard_color_tags)
    endforeach()
    # UsdLux colours and light textures with colorSpace metadata, with
    # UsdColorSpaceAPI on an ancestor and with an unknown tag
    # (tests/hydra/fixtures/light_color_tags.usda), in ACEScg: both loaders,
    # each checked against constants. Light colours convert on the host, so the
    # GPU devices share the result.
    prism_add_parity_fixture(NAME light_color_tags SCENE tests/hydra/fixtures/light_color_tags.usda
        WIDTH 128 HEIGHT 64 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.005
        ARGS --max-depth 2 --working-space acescg)
    foreach(_loader cli hydra)
        add_test(NAME prism_light_color_tags_${_loader}
            COMMAND prism_color_management_test --check-light-tags
                "${prism_parity_light_color_tags_dir}/${_loader}/image.exr")
        set_tests_properties(prism_light_color_tags_${_loader} PROPERTIES
            ENVIRONMENT "${_prism_color_env}" FIXTURES_REQUIRED prism_parity_light_color_tags)
    endforeach()
    # The same scenes on each GPU device (CLI) against the CPU (Hydra): the
    # GPU fallback converts the vertex displayColor through its matrix. Every
    # patch of the GPU image is checked against its expected value as well.
    # light_color_tags: camera-visible textured rect lights, flat over their
    # whole area on every device.
    set(_prism_untagged_gpu_devices "")
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_untagged_gpu_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_untagged_gpu_devices metal)
    endif()
    foreach(_device IN LISTS _prism_untagged_gpu_devices)
        prism_add_parity_fixture(NAME untagged_colors_${_device} SCENE tests/hydra/fixtures/untagged_colors.usda
            WIDTH 128 HEIGHT 64 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.005 CLI_DEVICE ${_device}
            ARGS --max-depth 2 --working-space acescg)
        add_test(NAME prism_untagged_colors_${_device}_check
            COMMAND prism_color_management_test --check-untagged
                "${prism_parity_untagged_colors_${_device}_dir}/cli/image.exr" acescg lin_rec709)
        set_tests_properties(prism_untagged_colors_${_device}_check PROPERTIES
            ENVIRONMENT "${_prism_color_env}" FIXTURES_REQUIRED prism_parity_untagged_colors_${_device})
        prism_add_parity_fixture(NAME untagged_tags_${_device} SCENE tests/hydra/fixtures/untagged_tags.usda
            WIDTH 160 HEIGHT 128 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.005 CLI_DEVICE ${_device}
            ARGS --max-depth 2 --working-space acescg)
        add_test(NAME prism_untagged_tags_${_device}_check
            COMMAND prism_color_management_test --check-tags
                "${prism_parity_untagged_tags_${_device}_dir}/cli/image.exr" lin_rec709)
        set_tests_properties(prism_untagged_tags_${_device}_check PROPERTIES
            ENVIRONMENT "${_prism_color_env}" FIXTURES_REQUIRED prism_parity_untagged_tags_${_device})
        prism_add_parity_fixture(NAME light_color_tags_${_device} SCENE tests/hydra/fixtures/light_color_tags.usda
            WIDTH 128 HEIGHT 64 SPP 64 TOLERANCE 0.01 MEAN_TOLERANCE 0.005 CLI_DEVICE ${_device}
            ARGS --max-depth 2 --working-space acescg)
        add_test(NAME prism_light_color_tags_${_device}_check
            COMMAND prism_color_management_test --check-light-tags
                "${prism_parity_light_color_tags_${_device}_dir}/cli/image.exr")
        set_tests_properties(prism_light_color_tags_${_device}_check PROPERTIES
            ENVIRONMENT "${_prism_color_env}" FIXTURES_REQUIRED prism_parity_light_color_tags_${_device})
    endforeach()
    # Colour constants and an image authored on an OpenPBR surface with and
    # without colorSpace metadata, in each working space. Besides the pixels
    # the images must carry the same colour space tags: the Hydra tool wrote
    # the environment's space on images rendered in another one.
    foreach(_space acescg lin_rec709)
        prism_add_parity_fixture(NAME colorspace_open_pbr_${_space}
            SCENE tests/hydra/fixtures/colorspace_open_pbr.usda
            WIDTH 160 HEIGHT 120 SPP 64 TOLERANCE 0.03 MEAN_TOLERANCE 0.005
            ARGS --max-depth 2 --working-space ${_space})
        add_test(NAME prism_colorspace_open_pbr_${_space}_tags
            COMMAND prism_compare_images
                "${prism_parity_colorspace_open_pbr_${_space}_dir}/cli/image.exr"
                "${prism_parity_colorspace_open_pbr_${_space}_dir}/hydra/image.exr"
                --same-tags --tolerance 1)
        set_tests_properties(prism_colorspace_open_pbr_${_space}_tags PROPERTIES
            FIXTURES_REQUIRED prism_parity_colorspace_open_pbr_${_space})
    endforeach()
    # UsdRenderSettings.renderingColorSpace sets the working space in both
    # loaders (the same image as --working-space lin_rec709); --working-space
    # and prism:color:workingSpace take precedence over it.
    prism_add_parity_fixture(NAME color_rendering_space SCENE tests/hydra/fixtures/color_rendering_space.usda
        WIDTH 128 HEIGHT 64 SPP 4 ARGS --max-depth 1)
    prism_add_parity_fixture(NAME color_rendering_space_flag SCENE tests/hydra/fixtures/color_rendering_space.usda
        WIDTH 128 HEIGHT 64 SPP 4 ARGS --max-depth 1 --working-space acescg)
    prism_add_parity_fixture(NAME color_rendering_space_setting
        SCENE tests/hydra/fixtures/color_rendering_space_setting.usda WIDTH 128 HEIGHT 64 SPP 4 ARGS --max-depth 1)
    foreach(_case color_rendering_space:lin_rec709 color_rendering_space_flag:acescg
            color_rendering_space_setting:acescg)
        string(REPLACE ":" ";" _parts "${_case}")
        list(GET _parts 0 _name)
        list(GET _parts 1 _space)
        foreach(_loader cli hydra)
            add_test(NAME prism_${_name}_${_loader}_patches
                COMMAND prism_color_management_test --check-patches
                    "${prism_parity_${_name}_dir}/${_loader}/image.exr" ${_space})
            set_tests_properties(prism_${_name}_${_loader}_patches PROPERTIES
                ENVIRONMENT "${_prism_color_env}" FIXTURES_REQUIRED prism_parity_${_name})
            add_test(NAME prism_${_name}_${_loader}_matches_working_space
                COMMAND prism_compare_images "${prism_parity_color_${_space}_dir}/${_loader}/image.exr"
                    "${prism_parity_${_name}_dir}/${_loader}/image.exr" --exact)
            set_tests_properties(prism_${_name}_${_loader}_matches_working_space PROPERTIES
                FIXTURES_REQUIRED "prism_parity_${_name};prism_parity_color_${_space}")
        endforeach()
    endforeach()
    add_test(NAME prism_color_view_render
        COMMAND PrismRT --scene "${_prism_color_fixture}" --camera /World/Camera
            --width 128 --height 64 --spp 4 --max-depth 1 ${_prism_fixed_sampling} --device cpu --working-space acescg
            --output "${_prism_color}/cli_view.png")
    set_tests_properties(prism_color_view_render PROPERTIES
        ENVIRONMENT "${_prism_color_env}" FIXTURES_SETUP prism_color_view)
    add_test(NAME prism_color_view_once_test
        COMMAND prism_color_management_test --check-view "${prism_parity_color_acescg_dir}/cli/image.exr"
            "${_prism_color}/cli_view.png" ACEScg "sRGB - Display" "Un-tone-mapped")
    set_tests_properties(prism_color_view_once_test PROPERTIES
        ENVIRONMENT "${_prism_color_env}" FIXTURES_REQUIRED "prism_color_view;prism_parity_color_acescg")
    # With the built-in config and no view the 8-bit output is Un-tone-mapped (the test above); a
    # view that is asked for wins; a config of the user's own keeps its own default view.
    add_test(NAME prism_color_view_explicit_render
        COMMAND PrismRT --scene "${_prism_color_fixture}" --camera /World/Camera
            --width 128 --height 64 --spp 4 --max-depth 1 ${_prism_fixed_sampling} --device cpu --working-space acescg
            --view "ACES 2.0 - SDR 100 nits (Rec.709)" --output "${_prism_color}/cli_view_aces.png")
    set_tests_properties(prism_color_view_explicit_render PROPERTIES
        ENVIRONMENT "${_prism_color_env}" FIXTURES_SETUP prism_color_view_explicit)
    add_test(NAME prism_color_view_explicit_test
        COMMAND prism_color_management_test --check-view "${prism_parity_color_acescg_dir}/cli/image.exr"
            "${_prism_color}/cli_view_aces.png" ACEScg "sRGB - Display" "ACES 2.0 - SDR 100 nits (Rec.709)")
    set_tests_properties(prism_color_view_explicit_test PROPERTIES
        ENVIRONMENT "${_prism_color_env}" FIXTURES_REQUIRED "prism_color_view_explicit;prism_parity_color_acescg")

    # Hydra output space (docs/color_management.md, "Output space"): a stock
    # Hdx host in sRGB mode, with no Prism settings, shows the ColorChecker as
    # the CLI renders it in linear Rec.709; a linear Rec.709 output of an ACEScg
    # working space is the working-space output times the matrix; colour-management failures fall
    # back with a warning instead of failing the render.
    set(_prism_macbeth "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/color_macbeth.usda")
    set(_prism_macbeth_args 192 128 16 --max-depth 2 ${_prism_fixed_sampling})
    add_test(NAME prism_color_host_srgb_cli_render
        COMMAND PrismRT --scene "${_prism_macbeth}" --camera /World/Camera --width 192 --height 128 --spp 16
            --max-depth 2 ${_prism_fixed_sampling} --device cpu --working-space lin_rec709
            --output "${_prism_color}/macbeth_cli_rec709.exr")
    add_test(NAME prism_color_host_srgb_hydra_render
        COMMAND prism_hydra_render "${_prism_macbeth}" /World/Camera "${_prism_color}/macbeth_host_srgb.png"
            ${_prism_macbeth_args} --host-srgb --default-dome false)
    add_test(NAME prism_color_output_working_render
        COMMAND prism_hydra_render "${_prism_macbeth}" /World/Camera "${_prism_color}/macbeth_working.exr"
            ${_prism_macbeth_args} --working-space acescg --output-space working)
    add_test(NAME prism_color_output_default_render
        COMMAND prism_hydra_render "${_prism_macbeth}" /World/Camera "${_prism_color}/macbeth_default.exr"
            ${_prism_macbeth_args} --working-space acescg --output-space lin_rec709)
    set_tests_properties(prism_color_host_srgb_cli_render prism_color_host_srgb_hydra_render
        prism_color_output_working_render prism_color_output_default_render PROPERTIES
        ENVIRONMENT "${_prism_color_env}" FIXTURES_SETUP prism_color_output)
    add_test(NAME prism_color_host_srgb_test
        COMMAND prism_color_management_test --check-host-srgb "${_prism_color}/macbeth_cli_rec709.exr"
            "${_prism_color}/macbeth_host_srgb.png")
    add_test(NAME prism_color_output_space_matrix
        COMMAND prism_color_management_test --check-output-matrix "${_prism_color}/macbeth_working.exr"
            "${_prism_color}/macbeth_default.exr" ACEScg)
    set_tests_properties(prism_color_host_srgb_test prism_color_output_space_matrix PROPERTIES
        ENVIRONMENT "${_prism_color_env}" FIXTURES_REQUIRED prism_color_output)
    foreach(_case missing_config:${_prism_color}/no_such_config.ocio
            no_rec709:${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/ocio_no_rec709.ocio)
        string(FIND "${_case}" ":" _colon)
        string(SUBSTRING "${_case}" 0 ${_colon} _name)
        math(EXPR _colon "${_colon} + 1")
        string(SUBSTRING "${_case}" ${_colon} -1 _config)
        add_test(NAME prism_hydra_color_fallback_${_name}_render
            COMMAND prism_hydra_render "${_prism_macbeth}" /World/Camera
                "${_prism_color}/macbeth_fallback_${_name}.png" ${_prism_macbeth_args} --host-srgb --default-dome false)
        set_tests_properties(prism_hydra_color_fallback_${_name}_render PROPERTIES
            ENVIRONMENT "${_prism_color_env};OCIO=${_config}"
            PASS_REGULAR_EXPRESSION "using the built-in OpenColorIO config"
            FIXTURES_SETUP prism_color_fallback_${_name})
        # The built-in config with the default working space: the same image.
        add_test(NAME prism_hydra_color_fallback_${_name}_test
            COMMAND prism_compare_images "${_prism_color}/macbeth_host_srgb.png"
                "${_prism_color}/macbeth_fallback_${_name}.png" --exact)
        set_tests_properties(prism_hydra_color_fallback_${_name}_test PROPERTIES
            FIXTURES_REQUIRED "prism_color_fallback_${_name};prism_color_output")
    endforeach()
    # Pass-through colour management (what a host without a usable OpenColorIO
    # config gets; PRISM_COLOR_PASS_THROUGH forces it): linear Rec.709 working
    # space, and the tagged colours and the sRGB texture still decode.
    add_test(NAME prism_hydra_color_pass_through_render
        COMMAND prism_hydra_render "${_prism_color_fixture}" /World/Camera "${_prism_color}/pass_through.exr"
            128 64 4 --max-depth 1 --adaptive-threshold 0 --seed 0 --default-dome false)
    set_tests_properties(prism_hydra_color_pass_through_render PROPERTIES
        ENVIRONMENT "${_prism_color_env};PRISM_COLOR_PASS_THROUGH=1"
        PASS_REGULAR_EXPRESSION "colour management is pass-through"
        FIXTURES_SETUP prism_color_pass_through)
    add_test(NAME prism_hydra_color_pass_through_patches
        COMMAND prism_color_management_test --check-patches "${_prism_color}/pass_through.exr" lin_rec709)
    set_tests_properties(prism_hydra_color_pass_through_patches PROPERTIES
        ENVIRONMENT "${_prism_color_env}" FIXTURES_REQUIRED prism_color_pass_through)
    # Unknown display and view names are only recorded by the delegate.
    add_test(NAME prism_hydra_color_fallback_unknown_view
        COMMAND prism_hydra_render "${_prism_macbeth}" /World/Camera "${_prism_color}/macbeth_unknown_view.exr"
            ${_prism_macbeth_args} --display "No such display" --view "No such view")
    set_tests_properties(prism_hydra_color_fallback_unknown_view PROPERTIES ENVIRONMENT "${_prism_color_env}")

    set(_prism_legacy "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/legacy_rec709")
    # The stored images were rendered with the whole-sample clamp at 10 and no
    # per-contribution clamp: the same clamps keep them comparable.
    set(_prism_legacy_view --working-space lin_rec709 --display "Gamma 2.2 Rec.709 - Display" --view Un-tone-mapped
        --max-sample-radiance 10 --max-indirect-radiance 0)
    foreach(_output CornellBox.png QuadTest.png QuadTest.exr)
        string(REGEX REPLACE "\\..*$" "" _scene "${_output}")
        string(REPLACE "." "_" _name "${_output}")
        add_test(NAME prism_color_legacy_cli_${_name}_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/${_scene}.usda"
                --camera /World/Camera --width 96 --height 64 --spp 16 ${_prism_fixed_sampling} --device cpu ${_prism_legacy_view}
                --output "${_prism_color}/legacy_cli_${_output}")
        add_test(NAME prism_color_legacy_cli_${_name}_test
            COMMAND prism_compare_images "${_prism_legacy}/cli_${_output}" "${_prism_color}/legacy_cli_${_output}")
        set_tests_properties(prism_color_legacy_cli_${_name}_render PROPERTIES
            ENVIRONMENT "${_prism_color_env}" FIXTURES_SETUP prism_color_legacy_${_name})
        set_tests_properties(prism_color_legacy_cli_${_name}_test PROPERTIES
            FIXTURES_REQUIRED prism_color_legacy_${_name})
    endforeach()
    foreach(_fixture parity lights)
        add_test(NAME prism_color_legacy_hydra_${_fixture}_render
            COMMAND prism_hydra_render "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_fixture}.usda"
                /World/Camera "${_prism_color}/legacy_hydra_${_fixture}.exr" 64 64 16 --working-space lin_rec709 ${_prism_fixed_sampling} --default-dome false)
        add_test(NAME prism_color_legacy_hydra_${_fixture}_test
            COMMAND prism_compare_images "${_prism_legacy}/hydra_${_fixture}.exr"
                "${_prism_color}/legacy_hydra_${_fixture}.exr")
        set_tests_properties(prism_color_legacy_hydra_${_fixture}_render PROPERTIES
            ENVIRONMENT "${_prism_color_env}" FIXTURES_SETUP prism_color_legacy_hydra_${_fixture})
        set_tests_properties(prism_color_legacy_hydra_${_fixture}_test PROPERTIES
            FIXTURES_REQUIRED prism_color_legacy_hydra_${_fixture})
    endforeach()
endif()

# CLI-vs-Hydra parity (cmake/PrismParity.cmake, docs/hydra_internals.md): every scene
# feature both loaders support has a fixture here, rendered by both on the CPU
# device and compared. Add one prism_add_parity_fixture call per fixture.
if(TARGET prism_hydra_render AND TARGET prism_compare_images)
    prism_add_parity_fixture(NAME parity SCENE tests/hydra/fixtures/parity.usda)
    # Lights are sampled in another order: noise, not bias (the mean agrees).
    prism_add_parity_fixture(NAME lights SCENE tests/hydra/fixtures/lights.usda
        TOLERANCE 0.1 MEAN_TOLERANCE 0.01)
    prism_add_parity_fixture(NAME cutout_clear SCENE tests/hydra/fixtures/cutout_clear.usda)
    # BasisCurves as round tubes: types, bases, wraps, widths (and the default
    # width), ribbons, an invalid curve, and native and point instancing.
    prism_add_parity_fixture(NAME curves_bases SCENE tests/hydra/fixtures/curves_bases.usda WIDTH 96 HEIGHT 96)
    prism_add_parity_fixture(NAME curves_wrap SCENE tests/hydra/fixtures/curves_wrap.usda WIDTH 96 HEIGHT 96)
    prism_add_parity_fixture(NAME curves_widths SCENE tests/hydra/fixtures/curves_widths.usda WIDTH 96 HEIGHT 96)
    prism_add_parity_fixture(NAME curves_tapers SCENE tests/hydra/fixtures/curves_tapers.usda WIDTH 96 HEIGHT 96)
    prism_add_parity_fixture(NAME curves_default_width SCENE tests/hydra/fixtures/curves_widths.usda
        WIDTH 96 HEIGHT 96 ARGS --default-curve-width 0.6)
    prism_add_parity_fixture(NAME curves_compact SCENE tests/hydra/fixtures/curves_bases.usda
        WIDTH 96 HEIGHT 96 ARGS --curve-acceleration compact)
    prism_add_parity_fixture(NAME curves_fast SCENE tests/hydra/fixtures/curves_bases.usda
        WIDTH 96 HEIGHT 96 ARGS --curve-acceleration fast)
    prism_add_parity_fixture(NAME curves_instanced SCENE tests/hydra/fixtures/curves_instanced.usda
        WIDTH 96 HEIGHT 96)
    prism_add_parity_fixture(NAME curves_linking SCENE tests/hydra/fixtures/curves_linking.usda
        WIDTH 96 HEIGHT 64)
    # The same curves on each GPU device (procedural boxes) against the CPU's:
    # the CLI on the GPU, and the delegate on it once.
    set(_prism_curves_gpu_devices "")
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_curves_gpu_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_curves_gpu_devices metal)
    endif()
    foreach(_device IN LISTS _prism_curves_gpu_devices)
        foreach(_curves IN ITEMS bases wrap widths tapers instanced)
            prism_add_parity_fixture(NAME curves_${_curves}_${_device} SCENE tests/hydra/fixtures/curves_${_curves}.usda
                WIDTH 96 HEIGHT 96 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 CLI_DEVICE ${_device})
        endforeach()
        prism_add_parity_fixture(NAME curves_linking_${_device} SCENE tests/hydra/fixtures/curves_linking.usda
            WIDTH 96 HEIGHT 64 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 CLI_DEVICE ${_device})
        prism_add_parity_fixture(NAME curves_instanced_hydra_${_device} SCENE tests/hydra/fixtures/curves_instanced.usda
            WIDTH 96 HEIGHT 96 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 HYDRA_DEVICE ${_device})
    endforeach()
    # The hair BSDF on curves (and a hair material on a sphere: black), and
    # its white furnace: every pixel renders the dome's radiance.
    prism_add_parity_fixture(NAME curves_hair SCENE tests/hydra/fixtures/curves_hair.usda
        WIDTH 96 HEIGHT 96 SPP 64 TOLERANCE 0.03)
    # The hair material on the sphere gives a warning on every device.
    foreach(_device IN ITEMS cpu ${_prism_curves_gpu_devices})
        add_test(NAME prism_curves_hair_on_surface_warning_${_device}
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/curves_hair.usda"
                --camera /World/Camera --width 16 --height 16 --spp 1 ${_prism_fixed_sampling} --seed 0
                --device ${_device} --output "${CMAKE_BINARY_DIR}/parity/curves_hair_warning/${_device}.exr")
        set_tests_properties(prism_curves_hair_on_surface_warning_${_device} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${_device}"
            PASS_REGULAR_EXPRESSION "hair BSDF is bound to geometry other than curves")
    endforeach()
    prism_add_parity_fixture(NAME curves_hair_furnace SCENE tests/hydra/fixtures/curves_hair_furnace.usda
        WIDTH 64 HEIGHT 64 SPP 32)
    foreach(_frontend IN ITEMS cli hydra)
        add_test(NAME prism_parity_curves_hair_furnace_${_frontend}_white
            COMMAND prism_compare_images "${prism_parity_curves_hair_furnace_dir}/${_frontend}/image.exr"
                --expect-mean 1 --mean-tolerance 0.01 --max-dark-fraction 0.9 0.01)
        set_tests_properties(prism_parity_curves_hair_furnace_${_frontend}_white PROPERTIES
            FIXTURES_REQUIRED prism_parity_curves_hair_furnace)
    endforeach()
    # The hair BSDF's albedo AOV (the sample weight): 1 on a white fibre, the
    # directional albedo (as the colour after one scattering) on an absorbing one.
    prism_add_parity_fixture(NAME curves_hair_albedo SCENE tests/hydra/fixtures/curves_hair_albedo.usda
        PRODUCTS curves_hair_albedo.exr LAYERS curves_hair_albedo.exr:Albedo)
    foreach(_frontend IN ITEMS cli hydra)
        set(_image "${prism_parity_curves_hair_albedo_dir}/${_frontend}/curves_hair_albedo.exr")
        add_test(NAME prism_parity_curves_hair_albedo_${_frontend}_white
            COMMAND prism_compare_images "${_image}" --expect-mean 1 --mean-tolerance 0.005 --layer Albedo
                --crop 14 0 26 64)
        add_test(NAME prism_parity_curves_hair_albedo_${_frontend}_tinted
            COMMAND prism_compare_images "${_image}" --expect-mean 0.315 --mean-tolerance 0.01 --layer Albedo
                --crop 38 0 50 64)
        add_test(NAME prism_parity_curves_hair_albedo_${_frontend}_tinted_color
            COMMAND prism_compare_images "${_image}" --expect-mean 0.315 --mean-tolerance 0.01 --crop 38 0 50 64)
        set_tests_properties(prism_parity_curves_hair_albedo_${_frontend}_white
            prism_parity_curves_hair_albedo_${_frontend}_tinted prism_parity_curves_hair_albedo_${_frontend}_tinted_color
            PROPERTIES FIXTURES_REQUIRED prism_parity_curves_hair_albedo)
    endforeach()
    # Where two segments of a hair join it looks as in the middle of one.
    prism_add_parity_fixture(NAME curves_hair_joint SCENE tests/hydra/fixtures/curves_hair_joints.usda
        CAMERA /World/Joint SPP 256 TOLERANCE 0.03)
    prism_add_parity_fixture(NAME curves_hair_middle SCENE tests/hydra/fixtures/curves_hair_joints.usda
        CAMERA /World/Middle SPP 256 TOLERANCE 0.03)
    foreach(_frontend IN ITEMS cli hydra)
        add_test(NAME prism_parity_curves_hair_joint_${_frontend}_as_middle
            COMMAND prism_compare_images "${prism_parity_curves_hair_middle_dir}/${_frontend}/image.exr"
                "${prism_parity_curves_hair_joint_dir}/${_frontend}/image.exr" --tolerance 0.01 --mean-tolerance 0.003)
        set_tests_properties(prism_parity_curves_hair_joint_${_frontend}_as_middle PROPERTIES
            FIXTURES_REQUIRED "prism_parity_curves_hair_joint;prism_parity_curves_hair_middle")
    endforeach()
    # Hair BSDFs with a cutout: constant (0.5) and varying along the fibres.
    prism_add_parity_fixture(NAME curves_hair_cutout SCENE tests/hydra/fixtures/curves_hair_cutout.usda
        WIDTH 96 HEIGHT 64 SPP 64 TOLERANCE 0.03)
    # The hair BSDF on each GPU device (the CLI) against the CPU (the delegate),
    # with the furnace and albedo expectations on the GPU images.
    foreach(_device IN LISTS _prism_curves_gpu_devices)
        prism_add_parity_fixture(NAME curves_hair_${_device} SCENE tests/hydra/fixtures/curves_hair.usda
            WIDTH 96 HEIGHT 96 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 CLI_DEVICE ${_device})
        prism_add_parity_fixture(NAME curves_hair_cutout_${_device} SCENE tests/hydra/fixtures/curves_hair_cutout.usda
            WIDTH 96 HEIGHT 64 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 CLI_DEVICE ${_device})
        prism_add_parity_fixture(NAME curves_hair_furnace_${_device} SCENE tests/hydra/fixtures/curves_hair_furnace.usda
            WIDTH 64 HEIGHT 64 SPP 32 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 CLI_DEVICE ${_device})
        add_test(NAME prism_parity_curves_hair_furnace_${_device}_white
            COMMAND prism_compare_images "${prism_parity_curves_hair_furnace_${_device}_dir}/cli/image.exr"
                --expect-mean 1 --mean-tolerance 0.01 --max-dark-fraction 0.9 0.01)
        set_tests_properties(prism_parity_curves_hair_furnace_${_device}_white PROPERTIES
            FIXTURES_REQUIRED prism_parity_curves_hair_furnace_${_device})
        prism_add_parity_fixture(NAME curves_hair_joint_${_device} SCENE tests/hydra/fixtures/curves_hair_joints.usda
            CAMERA /World/Joint SPP 256 TOLERANCE 0.02 MEAN_TOLERANCE 0.005 CLI_DEVICE ${_device})
        prism_add_parity_fixture(NAME curves_hair_albedo_${_device} SCENE tests/hydra/fixtures/curves_hair_albedo.usda
            TOLERANCE 0.05 MEAN_TOLERANCE 0.01 CLI_DEVICE ${_device}
            PRODUCTS curves_hair_albedo.exr LAYERS curves_hair_albedo.exr:Albedo)
        set(_image "${prism_parity_curves_hair_albedo_${_device}_dir}/cli/curves_hair_albedo.exr")
        add_test(NAME prism_parity_curves_hair_albedo_${_device}_white
            COMMAND prism_compare_images "${_image}" --expect-mean 1 --mean-tolerance 0.005 --layer Albedo
                --crop 14 0 26 64)
        add_test(NAME prism_parity_curves_hair_albedo_${_device}_tinted
            COMMAND prism_compare_images "${_image}" --expect-mean 0.315 --mean-tolerance 0.01 --layer Albedo
                --crop 38 0 50 64)
        add_test(NAME prism_parity_curves_hair_albedo_${_device}_tinted_color
            COMMAND prism_compare_images "${_image}" --expect-mean 0.315 --mean-tolerance 0.01 --crop 38 0 50 64)
        set_tests_properties(prism_parity_curves_hair_albedo_${_device}_white prism_parity_curves_hair_albedo_${_device}_tinted
            prism_parity_curves_hair_albedo_${_device}_tinted_color
            PROPERTIES FIXTURES_REQUIRED prism_parity_curves_hair_albedo_${_device})
    endforeach()
    # Emissive analytic spheres sampled as lights (prism:paths:emissiveSphereNee on the
    # RenderSettings prim): both loaders build the same sphere records.
    prism_add_parity_fixture(NAME emissive_spheres SCENE tests/hydra/fixtures/emissive_spheres_nee.usda NO_DOME
        WIDTH 64 HEIGHT 64 SPP 64 TOLERANCE 0.1 MEAN_TOLERANCE 0.01 ARGS --render-settings /Render/Settings)
    # One-sided emitters and a one-sided card under mirroring transforms (scale -1, a mirrored
    # point instance, leftHanded): a mirror keeps the front on the side the mesh's own winding
    # names, so both loaders render the picture of the same scene authored without a mirror.
    # The loaders sample the lights in another order: noise, not bias.
    prism_add_parity_fixture(NAME mirrored_emitters SCENE tests/hydra/fixtures/mirrored_emitters.usda NO_DOME
        WIDTH 96 HEIGHT 64 SPP 64 TOLERANCE 0.2 MEAN_TOLERANCE 0.03)
    # Rotated, non-uniformly scaled and mirrored point instances of an emitter and a one-sided card:
    # a placed hit shades as the same mesh flattened into world space, in both loaders.
    prism_add_parity_fixture(NAME mirrored_placements SCENE tests/hydra/fixtures/mirrored_placements.usda NO_DOME
        WIDTH 96 HEIGHT 64 SPP 64 TOLERANCE 0.2 MEAN_TOLERANCE 0.03
        ARGS --render-settings /Render/Settings)
    add_test(NAME prism_mirrored_emitters_reference_render
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/mirrored_emitters_reference.usda"
            --camera /World/Camera --width 96 --height 64 --spp 64 ${_prism_fixed_sampling} --seed 0
            --device cpu --output "${CMAKE_BINARY_DIR}/parity/mirrored_emitters/reference.exr")
    set_tests_properties(prism_mirrored_emitters_reference_render PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
        FIXTURES_SETUP prism_mirrored_emitters_reference)
    foreach(_loader cli hydra)
        add_test(NAME prism_mirrored_emitters_${_loader}_matches_reference
            COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/parity/mirrored_emitters/${_loader}/image.exr"
                "${CMAKE_BINARY_DIR}/parity/mirrored_emitters/reference.exr" --tolerance 0.2 --mean-tolerance 0.03)
        set_tests_properties(prism_mirrored_emitters_${_loader}_matches_reference PROPERTIES
            FIXTURES_REQUIRED "prism_parity_mirrored_emitters;prism_mirrored_emitters_reference")
    endforeach()
    # Emissive quads close to analytic spheres: next-event estimation reaches the points
    # under them (shadow rays aim from their offset origin at the sampled point), as the
    # same scene lit by rect lights shows.
    foreach(_scene emitters_near_spheres emitters_near_spheres_reference)
        add_test(NAME prism_${_scene}_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_scene}.usda"
                --camera-position 250,60,300 --camera-target 0,60,40 --vfov 70
                --width 96 --height 64 --spp 64 ${_prism_fixed_sampling} --seed 0
                --device cpu --output "${CMAKE_BINARY_DIR}/emitters_near_spheres/${_scene}.exr")
        set_tests_properties(prism_${_scene}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
            FIXTURES_SETUP prism_${_scene}_image)
    endforeach()
    add_test(NAME prism_emitters_near_spheres_match_rect_lights
        COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/emitters_near_spheres/emitters_near_spheres.exr"
            "${CMAKE_BINARY_DIR}/emitters_near_spheres/emitters_near_spheres_reference.exr"
            --tolerance 0.1 --mean-tolerance 0.01)
    set_tests_properties(prism_emitters_near_spheres_match_rect_lights PROPERTIES
        FIXTURES_REQUIRED "prism_emitters_near_spheres_image;prism_emitters_near_spheres_reference_image")
    # Camera rays through pixel centres (--pixel-centers, prism:sampling:pixelCenters): both
    # loaders render the 8 x 8 texels of an unlit quad exactly.
    prism_add_parity_fixture(NAME pixel_centers SCENE tests/hydra/fixtures/pixel_centers.usda
        WIDTH 8 HEIGHT 8 SPP 4 ARGS --pixel-centers true --working-space lin_rec709)
    # With pixel centres the image is the texture whatever the seed, and the
    # texture exactly; with random samples (the default) it is not.
    set(_prism_pixel_centers_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/pixel_centers.usda")
    set(_prism_pixel_centers_texels "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/pixel_centers_texels.ppm")
    foreach(_case "centre_seed1;true;1" "centre_seed2;true;2" "random_seed1;false;1")
        list(GET _case 0 _name)
        list(GET _case 1 _centers)
        list(GET _case 2 _seed)
        add_test(NAME prism_pixel_centers_${_name}_render
            COMMAND PrismRT --scene "${_prism_pixel_centers_scene}" --camera /World/Camera --width 8 --height 8
                --spp 4 ${_prism_fixed_sampling} --seed ${_seed} --device cpu --pixel-centers ${_centers}
                --working-space lin_rec709 --max-sample-radiance 0 --max-indirect-radiance 0
                --output "${CMAKE_BINARY_DIR}/pixel_centers/${_name}.exr")
        set_tests_properties(prism_pixel_centers_${_name}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
            FIXTURES_SETUP prism_pixel_centers_${_name})
    endforeach()
    add_test(NAME prism_pixel_centers_seed_independent
        COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/pixel_centers/centre_seed1.exr"
            "${CMAKE_BINARY_DIR}/pixel_centers/centre_seed2.exr" --exact)
    set_tests_properties(prism_pixel_centers_seed_independent PROPERTIES
        FIXTURES_REQUIRED "prism_pixel_centers_centre_seed1;prism_pixel_centers_centre_seed2")
    add_test(NAME prism_pixel_centers_texels
        COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/pixel_centers/centre_seed1.exr"
            "${_prism_pixel_centers_texels}" --tolerance 0.001 --mean-tolerance 0.001)
    set_tests_properties(prism_pixel_centers_texels PROPERTIES FIXTURES_REQUIRED prism_pixel_centers_centre_seed1)
    # The same comparison fails for random samples: the check is not vacuous.
    add_test(NAME prism_pixel_centers_random_is_not_texels
        COMMAND ${CMAKE_COMMAND} -DCOMPARE=$<TARGET_FILE:prism_compare_images>
            "-DREFERENCE=${CMAKE_BINARY_DIR}/pixel_centers/random_seed1.exr"
            "-DACTUAL=${_prism_pixel_centers_texels}" -DTOLERANCE=0.001
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/expect_compare_failure.cmake)
    set_tests_properties(prism_pixel_centers_random_is_not_texels PROPERTIES
        FIXTURES_REQUIRED prism_pixel_centers_random_seed1)
    # The Blackman-Harris pixel filter, which the other tests replace with the box: the devices and
    # both loaders filter alike in each feature, and ids stay the pixel centre's. The box differs
    # from it by more than each tolerance.
    prism_add_parity_fixture(NAME pixel_filter_caustic SCENE tests/hydra/fixtures/caustic_mirror.usda
        WIDTH 64 HEIGHT 64 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 ARGS --caustic-pass on
        CLI_ARGS --max-indirect-radiance 0 HYDRA_ARGS --indirect-clamp 0 ENV PRISM_PIXEL_FILTER=blackmanHarris)
    set(_prism_pixel_filter_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_pixel_filter_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_pixel_filter_devices metal)
    endif()
    foreach(_device IN LISTS _prism_pixel_filter_devices)
        set(_tag "")
        if(NOT _device STREQUAL "cpu")
            set(_tag "_${_device}")
        endif()
        prism_add_parity_fixture(NAME pixel_filter${_tag} SCENE tests/hydra/fixtures/id_aovs.usda
            PRODUCTS id_aovs.exr CLI_DEVICE ${_device} ENV PRISM_PIXEL_FILTER=blackmanHarris
            EXACT_LAYERS id_aovs.exr:ElementId id_aovs.exr:InstanceId RELABEL_LAYERS id_aovs.exr:PrimId)
        prism_add_parity_fixture(NAME pixel_filter_lens${_tag} SCENE assets/scenes/InOneWeekend.usda
            WIDTH 96 HEIGHT 54 SPP 64 TOLERANCE 0.02 CLI_DEVICE ${_device} ENV PRISM_PIXEL_FILTER=blackmanHarris)
        # One instant per sample index, the GPU devices' way (PRISM_MOTION_TIME).
        prism_add_parity_fixture(NAME pixel_filter_motion${_tag} SCENE tests/hydra/fixtures/motion_transform.usda
            SPP 64 ARGS --time 1 CLI_DEVICE ${_device}
            ENV PRISM_PIXEL_FILTER=blackmanHarris PRISM_MOTION_TIME=pass)
        prism_add_parity_fixture(NAME pixel_filter_adaptive${_tag} SCENE tests/hydra/fixtures/light_aovs.usda ADAPTIVE
            PRODUCTS light_aovs.exr LAYERS light_aovs.exr:Specular light_aovs.exr:Emission EXACT_LAYERS light_aovs.exr:Position
            TOLERANCE 0.02 ARGS --spp 256 CLI_DEVICE ${_device} ENV PRISM_PIXEL_FILTER=blackmanHarris)
        if(PRISM_ENABLE_OIDN)
            prism_add_parity_fixture(NAME pixel_filter_denoise${_tag} SCENE tests/hydra/fixtures/denoise_replace.usda
                PRODUCTS denoise.exr LAYERS denoise.exr:Denoised TOLERANCE 0.05 MEAN_TOLERANCE 0.01
                CLI_DEVICE ${_device} ENV PRISM_PIXEL_FILTER=blackmanHarris)
        endif()
    endforeach()
    prism_add_parity_fixture(NAME cutout_medium SCENE tests/hydra/fixtures/cutout_medium.usda)
    # Overlapping alpha-cutout cards in front of an opaque wall (OpaqueOccluders,
    # MDLMaterial::cutoutOpacity).
    prism_add_parity_fixture(NAME foliage_cards SCENE tests/hydra/fixtures/foliage_cards.usda)
    prism_add_parity_fixture(NAME sss_furnace SCENE tests/hydra/fixtures/sss_furnace.usda)
    # Sheen in several layer positions and in a white furnace, and thin films: on the CPU and with
    # the CLI on each GPU device.
    foreach(_device IN ITEMS cpu ${_prism_curves_gpu_devices})
        set(_tag "")
        set(_tolerances)
        if(NOT _device STREQUAL "cpu")
            set(_tag "_${_device}")
            set(_tolerances TOLERANCE 0.05 MEAN_TOLERANCE 0.01)
        endif()
        prism_add_parity_fixture(NAME sheen_materials${_tag} SCENE tests/hydra/fixtures/sheen_materials.usda
            WIDTH 192 HEIGHT 64 SPP 64 CLI_DEVICE ${_device} ${_tolerances})
        prism_add_parity_fixture(NAME sheen_furnace${_tag} SCENE tests/hydra/fixtures/sheen_furnace.usda
            WIDTH 128 HEIGHT 64 SPP 64 CLI_DEVICE ${_device} ${_tolerances})
        prism_add_parity_fixture(NAME thin_film_materials${_tag} SCENE tests/hydra/fixtures/thin_film_materials.usda
            WIDTH 256 HEIGHT 64 SPP 64 CLI_DEVICE ${_device} ${_tolerances})
    endforeach()
    # Auto media units (docs/site/media_units.md): OpenPBR lengths in
    # centimetres and raw VDF coefficients per metre, in a centimetre stage
    # and the same scene in metres, on both loaders (the delegate through
    # prism:materials:metersPerUnit, which prism_hydra_render sets from the
    # stage). The two stages render the same image.
    foreach(_units IN ITEMS cm m)
        prism_add_parity_fixture(NAME medium_units_${_units} SCENE tests/hydra/fixtures/medium_units_${_units}.usda
            SPP 64 ARGS --media-units auto)
    endforeach()
    add_test(NAME prism_medium_units_cm_m_match
        COMMAND prism_compare_images "${prism_parity_medium_units_cm_dir}/cli/image.exr"
            "${prism_parity_medium_units_m_dir}/cli/image.exr" --tolerance 0.005 --mean-tolerance 0.005)
    set_tests_properties(prism_medium_units_cm_m_match PROPERTIES
        FIXTURES_REQUIRED "prism_parity_medium_units_cm;prism_parity_medium_units_m")
    # Discrimination: the centimetre stage in scene units reads the raw
    # volume's coefficients per centimetre, a hundred times denser: it must
    # not match auto mode.
    add_test(NAME prism_medium_units_scene_render
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/medium_units_cm.usda"
            --camera /World/Camera --width 64 --height 64 --spp 64 --device cpu ${_prism_fixed_sampling} --seed 0
            --media-units scene --output "${prism_parity_medium_units_cm_dir}/scene.exr")
    set_tests_properties(prism_medium_units_scene_render PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
        FIXTURES_SETUP prism_medium_units_scene FAIL_REGULAR_EXPRESSION "metres per scene unit")
    add_test(NAME prism_medium_units_scene_differs
        COMMAND ${CMAKE_COMMAND} -DCOMPARE=$<TARGET_FILE:prism_compare_images>
            "-DREFERENCE=${prism_parity_medium_units_cm_dir}/cli/image.exr"
            "-DACTUAL=${prism_parity_medium_units_cm_dir}/scene.exr" -DTOLERANCE=0.005
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/expect_compare_failure.cmake)
    set_tests_properties(prism_medium_units_scene_differs PROPERTIES
        FIXTURES_REQUIRED "prism_parity_medium_units_cm;prism_medium_units_scene")
    # Class compilation keeps the unit ratio a class parameter, which the
    # materials sharing a program (Amber and Teal) must leave at its value.
    add_test(NAME prism_medium_units_class_render
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/medium_units_cm.usda"
            --camera /World/Camera --width 64 --height 64 --spp 64 --device cpu ${_prism_fixed_sampling} --seed 0
            --media-units auto --compile-mode class --output "${prism_parity_medium_units_cm_dir}/class.exr")
    set_tests_properties(prism_medium_units_class_render PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
        FIXTURES_SETUP prism_medium_units_class)
    add_test(NAME prism_medium_units_class_match
        COMMAND prism_compare_images "${prism_parity_medium_units_cm_dir}/cli/image.exr"
            "${prism_parity_medium_units_cm_dir}/class.exr" --tolerance 0.005 --mean-tolerance 0.005)
    set_tests_properties(prism_medium_units_class_match PROPERTIES
        FIXTURES_REQUIRED "prism_parity_medium_units_cm;prism_medium_units_class")
    # The load-time warning names the units (once, for a scene with media),
    # in auto mode only (the scene-mode render above fails on it).
    add_test(NAME prism_medium_units_warning
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/medium_units_cm.usda"
            --camera /World/Camera --width 8 --height 8 --spp 1 --device cpu ${_prism_fixed_sampling}
            --media-units auto --output "${prism_parity_medium_units_cm_dir}/warning.exr")
    set_tests_properties(prism_medium_units_warning PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
        PASS_REGULAR_EXPRESSION "0\\.01 metres per scene unit: with auto media units")
    # A coefficient that follows the world position is frozen at the entry
    # point of each path: both loaders report it once, naming the material.
    set(_volume_position_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/position_dependent_medium.usda")
    foreach(_loader cli hydra)
        if(_loader STREQUAL cli)
            set(_loader_exe $<TARGET_FILE:PrismRT>)
            set(_loader_args "--scene;${_volume_position_scene};--camera;/World/Camera;--width;8;--height;8;--spp;1;--device;cpu;${_prism_fixed_sampling};--output;${CMAKE_BINARY_DIR}/volume_warnings/cli/cli.exr")
        else()
            set(_loader_exe $<TARGET_FILE:prism_hydra_render>)
            set(_loader_args "${_volume_position_scene};/World/Camera;${CMAKE_BINARY_DIR}/volume_warnings/hydra/hydra.exr;8;8;1;${_prism_fixed_sampling}")
        endif()
        add_test(NAME prism_volume_warning_position_${_loader}
            COMMAND ${CMAKE_COMMAND} -DEXE=${_loader_exe} "-DARGS=${_loader_args}"
                "-DNEEDLE=coefficient changes with the position" -DCOUNT=1
                -DOUTPUT=${CMAKE_BINARY_DIR}/volume_warnings/${_loader}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/count_log_text.cmake)
        set_tests_properties(prism_volume_warning_position_${_loader} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
    endforeach()
    # A polygon mesh without normals is faceted on both loaders, and renders as
    # the same mesh with its faces' normals.
    prism_add_parity_fixture(NAME faceted_mesh SCENE tests/hydra/fixtures/faceted_mesh.usda SPP 64)
    # Concave faces (an L, an arrow, a star, concave quads in a material subset) leave their notches
    # open in both loaders, over a coloured background.
    prism_add_parity_fixture(NAME concave_polygons SCENE tests/hydra/fixtures/concave_polygons.usda NO_DOME)
    add_test(NAME prism_faceted_mesh_normals_render
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/faceted_mesh_normals.usda"
            --camera /World/Camera --width 64 --height 64 --spp 64 --device cpu ${_prism_fixed_sampling} --seed 0
            --output "${prism_parity_faceted_mesh_dir}/normals.exr")
    set_tests_properties(prism_faceted_mesh_normals_render PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu" FIXTURES_SETUP prism_faceted_mesh_normals)
    add_test(NAME prism_faceted_mesh_matches_face_normals
        COMMAND prism_compare_images "${prism_parity_faceted_mesh_dir}/normals.exr"
            "${prism_parity_faceted_mesh_dir}/cli/image.exr" --tolerance 0.001 --mean-tolerance 0.0005)
    set_tests_properties(prism_faceted_mesh_matches_face_normals PROPERTIES
        FIXTURES_REQUIRED "prism_parity_faceted_mesh;prism_faceted_mesh_normals")
    # A box with averaged vertex normals and a material normal that restores
    # its faces renders as the box with its faces' normals, also under a coat
    # with a map of its own; variants without a map, with a flat one, under an
    # unmapped coat and as thin glass.
    set(_prism_smoothed_box_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_smoothed_box_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_smoothed_box_devices metal)
    endif()
    foreach(_device IN LISTS _prism_smoothed_box_devices)
        set(_suffix "")
        set(_tolerances "")
        if(NOT _device STREQUAL "cpu")
            set(_suffix _${_device})
            set(_tolerances TOLERANCE 0.05 MEAN_TOLERANCE 0.01)
        endif()
        foreach(_box smoothed_box smoothed_box_unmapped smoothed_box_flat_map smoothed_box_coat
            smoothed_box_coat_map smoothed_box_thin_wall)
            prism_add_parity_fixture(NAME ${_box}${_suffix} SCENE tests/hydra/fixtures/${_box}.usda SPP 64
                CLI_DEVICE ${_device} NO_DOME ${_tolerances})
        endforeach()
        # The thin glass under a coat with a normal of its own: two mapped
        # normals at shadow rays' thin walls, which the compute kernel samples
        # apart from the paths' vertices.
        foreach(_box smoothed_box_thin_wall_coat smoothed_box_thin_wall_fine_maps)
            prism_add_parity_fixture(NAME ${_box}${_suffix} SCENE tests/hydra/fixtures/${_box}.usda SPP 64
                CLI_DEVICE ${_device} NO_DOME ${_tolerances} ENV PRISM_VULKAN_CALLABLES=0 PRISM_METAL_CALLABLES=0)
        endforeach()
    endforeach()
    foreach(_box smoothed_box smoothed_box_coat_map)
        # The rough coat's samples differ between the two meshes.
        set(_match_tolerances --tolerance 0.01 --mean-tolerance 0.002)
        if(_box STREQUAL "smoothed_box_coat_map")
            set(_match_tolerances --tolerance 0.02 --mean-tolerance 0.002)
        endif()
        add_test(NAME prism_${_box}_face_normals_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_box}_face_normals.usda"
                --camera /World/Camera --width 64 --height 64 --spp 64 --device cpu ${_prism_fixed_sampling} --seed 0
                --output "${prism_parity_${_box}_dir}/face_normals.exr")
        set_tests_properties(prism_${_box}_face_normals_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu" FIXTURES_SETUP prism_${_box}_face_normals)
        add_test(NAME prism_${_box}_matches_face_normals
            COMMAND prism_compare_images "${prism_parity_${_box}_dir}/face_normals.exr"
                "${prism_parity_${_box}_dir}/cli/image.exr" ${_match_tolerances})
        set_tests_properties(prism_${_box}_matches_face_normals PROPERTIES
            FIXTURES_REQUIRED "prism_parity_${_box};prism_${_box}_face_normals")
    endforeach()
    # A flat normal map loses no light on the averaged normals.
    add_test(NAME prism_smoothed_box_flat_map_matches_unmapped
        COMMAND prism_compare_images "${prism_parity_smoothed_box_unmapped_dir}/cli/image.exr"
            "${prism_parity_smoothed_box_flat_map_dir}/cli/image.exr" --tolerance 0.02 --mean-tolerance 0.002)
    set_tests_properties(prism_smoothed_box_flat_map_matches_unmapped PROPERTIES
        FIXTURES_REQUIRED "prism_parity_smoothed_box_unmapped;prism_parity_smoothed_box_flat_map")
    # A lamp in front of a card but behind its leaning vertex normals: subsurface and thin-walled
    # materials pass no light there, neither through the surface nor by a reflection from inside.
    # A leaf lit from behind keeps its light.
    set(_prism_leaning_normals_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_leaning_normals_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_leaning_normals_devices metal)
    endif()
    foreach(_device IN LISTS _prism_leaning_normals_devices)
        set(_suffix "")
        if(NOT _device STREQUAL "cpu")
            set(_suffix _${_device})
        endif()
        prism_add_parity_fixture(NAME leaning_normals${_suffix} SCENE tests/hydra/fixtures/leaning_normals.usda
            WIDTH 80 HEIGHT 16 SPP 64 CLI_DEVICE ${_device} NO_DOME)
        # Each card's columns and mean.
        foreach(_cards "diffuse|3 13|0.0558|0.002" "subsurface|19 29|0.0026|0.004" "thin_walled|35 45|0|0.0005"
                "mapped|51 61|0.005|0.005" "leaf|67 77|0.2879|0.005")
            string(REPLACE "|" ";" _cards "${_cards}")
            list(GET _cards 0 _name)
            list(GET _cards 1 _columns)
            list(GET _cards 2 _mean)
            list(GET _cards 3 _tolerance)
            string(REPLACE " " ";" _columns "${_columns}")
            list(GET _columns 0 _first)
            list(GET _columns 1 _last)
            add_test(NAME prism_leaning_normals_${_name}${_suffix}
                COMMAND prism_compare_images "${prism_parity_leaning_normals${_suffix}_dir}/cli/image.exr"
                    --expect-mean ${_mean} --mean-tolerance ${_tolerance} --crop ${_first} 4 ${_last} 12)
            set_tests_properties(prism_leaning_normals_${_name}${_suffix} PROPERTIES
                FIXTURES_REQUIRED prism_parity_leaning_normals${_suffix})
        endforeach()
    endforeach()
    # Lamps behind an open sheet and inside a block of rough glass: next-event estimation gives the
    # brightness of BSDF sampling alone (converged: the expected means).
    foreach(_device IN LISTS _prism_leaning_normals_devices)
        set(_suffix "")
        if(NOT _device STREQUAL "cpu")
            set(_suffix _${_device})
        endif()
        prism_add_parity_fixture(NAME rough_glass_lamps${_suffix} SCENE tests/hydra/fixtures/rough_glass_lamps.usda
            WIDTH 48 HEIGHT 24 SPP 256 CLI_DEVICE ${_device} NO_DOME)
        add_test(NAME prism_rough_glass_lamps_sheet${_suffix}
            COMMAND prism_compare_images "${prism_parity_rough_glass_lamps${_suffix}_dir}/cli/image.exr"
                --expect-mean 4.784 --mean-tolerance 0.15 --crop 7 7 17 17)
        add_test(NAME prism_rough_glass_lamps_block${_suffix}
            COMMAND prism_compare_images "${prism_parity_rough_glass_lamps${_suffix}_dir}/cli/image.exr"
                --expect-mean 5.014 --mean-tolerance 0.15 --crop 31 7 41 17)
        set_tests_properties(prism_rough_glass_lamps_sheet${_suffix} prism_rough_glass_lamps_block${_suffix} PROPERTIES
            FIXTURES_REQUIRED prism_parity_rough_glass_lamps${_suffix})
    endforeach()
    # A lamp inside coarse rough glass: next-event estimation gives the brightness of BSDF sampling alone.
    foreach(_sampling mis bsdf)
        add_test(NAME prism_inner_reflection_lamp_${_sampling}_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/inner_reflection_lamp.usda"
                --camera /World/Camera --width 32 --height 32 --spp 2048 --device cpu ${_prism_fixed_sampling} --seed 1
                --default-dome false --environment-sampling ${_sampling}
                --output "${CMAKE_BINARY_DIR}/inner_reflection_lamp_${_sampling}.exr")
        set_tests_properties(prism_inner_reflection_lamp_${_sampling}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_inner_reflection_lamp TIMEOUT 300)
    endforeach()
    add_test(NAME prism_inner_reflection_lamp
        COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/inner_reflection_lamp_bsdf.exr"
            "${CMAKE_BINARY_DIR}/inner_reflection_lamp_mis.exr" --tolerance 0.15 --mean-tolerance 0.03)
    set_tests_properties(prism_inner_reflection_lamp PROPERTIES FIXTURES_REQUIRED prism_inner_reflection_lamp)
    # gltf_pbr transmission with thickness 0 is thin-walled in both loaders;
    # the CLI's image shows the stripes behind the thin walls in place.
    prism_add_parity_fixture(NAME gltf_thin_walled SCENE tests/hydra/fixtures/gltf_thin_walled.usda
        WIDTH 160 HEIGHT 64 SPP 32)
    add_test(NAME prism_parity_gltf_thin_walled_check
        COMMAND prism_gltf_material_test --check-thin "${prism_parity_gltf_thin_walled_dir}/cli/image.exr")
    set_tests_properties(prism_parity_gltf_thin_walled_check PROPERTIES FIXTURES_REQUIRED prism_parity_gltf_thin_walled)
    # The back of a double-sided emissive gltf_pbr quad emits in both loaders
    # (its material's back-surface variant); a single-sided quad of the same
    # material, seen from the back, does not.
    prism_add_parity_fixture(NAME gltf_double_sided_emission SCENE tests/hydra/fixtures/gltf_double_sided_emission.usda
        WIDTH 96 HEIGHT 48 SPP 16 NO_DOME)
    foreach(_side cli hydra)
        add_test(NAME prism_parity_gltf_double_sided_emission_${_side}_check
            COMMAND prism_gltf_material_test --check-back-emission
                "${prism_parity_gltf_double_sided_emission_dir}/${_side}/image.exr")
        set_tests_properties(prism_parity_gltf_double_sided_emission_${_side}_check PROPERTIES
            FIXTURES_REQUIRED prism_parity_gltf_double_sided_emission)
    endforeach()
    # The same quads on each GPU device (CLI) against the CPU (Hydra): the
    # back-surface variant reaches the GPU's material programs.
    set(_prism_back_emission_gpu_devices "")
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_back_emission_gpu_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_back_emission_gpu_devices metal)
    endif()
    foreach(_device IN LISTS _prism_back_emission_gpu_devices)
        prism_add_parity_fixture(NAME gltf_double_sided_emission_${_device}
            SCENE tests/hydra/fixtures/gltf_double_sided_emission.usda
            WIDTH 96 HEIGHT 48 SPP 16 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 CLI_DEVICE ${_device} NO_DOME)
        add_test(NAME prism_parity_gltf_double_sided_emission_${_device}_check
            COMMAND prism_gltf_material_test --check-back-emission
                "${prism_parity_gltf_double_sided_emission_${_device}_dir}/cli/image.exr")
        set_tests_properties(prism_parity_gltf_double_sided_emission_${_device}_check PROPERTIES
            FIXTURES_REQUIRED prism_parity_gltf_double_sided_emission_${_device})
    endforeach()
    # Dispersion in both loaders: the gltf_pbr and open_pbr_surface wedges part
    # the edge behind them into colour; the gltf_pbr wedge of dispersion 0 (the
    # dispersive one's network with another value) does not.
    prism_add_parity_fixture(NAME dispersion SCENE tests/hydra/fixtures/dispersion.usda
        WIDTH 192 HEIGHT 96 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 ARGS --working-space lin_rec709)
    foreach(_side cli hydra)
        add_test(NAME prism_parity_dispersion_${_side}_check
            COMMAND prism_gltf_material_test --check-dispersion "${prism_parity_dispersion_dir}/${_side}/image.exr" ssn)
        set_tests_properties(prism_parity_dispersion_${_side}_check PROPERTIES FIXTURES_REQUIRED prism_parity_dispersion)
    endforeach()
    # The same wedges on each GPU device (CLI) against the CPU (Hydra): the
    # wavelength reaches the GPU's generated scene data functions.
    set(_prism_dispersion_gpu_devices "")
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_dispersion_gpu_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_dispersion_gpu_devices metal)
    endif()
    foreach(_device IN LISTS _prism_dispersion_gpu_devices)
        prism_add_parity_fixture(NAME dispersion_${_device} SCENE tests/hydra/fixtures/dispersion.usda
            WIDTH 192 HEIGHT 96 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 CLI_DEVICE ${_device}
            ARGS --working-space lin_rec709)
        add_test(NAME prism_parity_dispersion_${_device}_check
            COMMAND prism_gltf_material_test --check-dispersion "${prism_parity_dispersion_${_device}_dir}/cli/image.exr" ssn)
        set_tests_properties(prism_parity_dispersion_${_device}_check PROPERTIES
            FIXTURES_REQUIRED prism_parity_dispersion_${_device})
    endforeach()
    prism_add_parity_fixture(NAME preview_mtlx SCENE tests/hydra/fixtures/preview_mtlx_parity.usda)
    # A referenced .mtlx whose emission is a texture behind a remap, and a
    # thin-walled floor that does not emit: the floor's triangles must not
    # count against the (lowered) budget of emitters of varying emission, or
    # the CLI leaves the emitter out of its light table.
    prism_add_parity_fixture(NAME mtlx_emission SCENE tests/hydra/fixtures/mtlx_emission.usda NO_DOME
        ENV PRISM_MAX_VARYING_EMITTER_TRIANGLES=100)
    # A .mtlx document with colorspace="lin_rec709" referenced into a stage:
    # both loaders read its untagged colours as lin_rec709
    # (src/usd/mtlx_color_space.h), as the same network authored in UsdShade
    # with colorSpace metadata (tagged.usda) renders. Before the fix the
    # loaders agreed with each other but differed from tagged.usda by 0.104
    # normalized RMSE (1.0% mean); now all three are bit-identical (the
    # tolerance allows for float noise); see docs/materialx_compatibility_details.md.
    prism_add_parity_fixture(NAME mtlx_document_colorspace SCENE tests/hydra/fixtures/mtlx_document_colorspace.usda)
    # splittb splits on v (the repair splittb-axis): both loaders render the same split.
    prism_add_parity_fixture(NAME mtlx_splittb SCENE tests/hydra/fixtures/mtlx_splittb.usda NO_DOME)
    # libbsdf's Oren-Nayar returned NaN where the view ray runs along the
    # normal (one camera sample at this size, spp and seed): Hydra rejects a
    # non-finite colour AOV, prism_compare_images a non-finite pixel.
    prism_add_parity_fixture(NAME rough_diffuse_normal_incidence
        SCENE tests/hydra/fixtures/rough_diffuse_normal_incidence.usda WIDTH 256 HEIGHT 170 SPP 256)
    add_test(NAME prism_mtlx_document_colorspace_tagged
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/mtlx_document_colorspace/tagged.usda"
            --camera /World/Camera --width 64 --height 64 --spp 16 --device cpu ${_prism_fixed_sampling}
            --output "${prism_parity_mtlx_document_colorspace_dir}/tagged/image.exr")
    set_tests_properties(prism_mtlx_document_colorspace_tagged PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
        FIXTURES_SETUP prism_mtlx_document_colorspace_tagged)
    add_test(NAME prism_mtlx_document_colorspace_matches_tagged
        COMMAND prism_compare_images "${prism_parity_mtlx_document_colorspace_dir}/cli/image.exr"
            "${prism_parity_mtlx_document_colorspace_dir}/tagged/image.exr" --tolerance 0.0001)
    set_tests_properties(prism_mtlx_document_colorspace_matches_tagged PROPERTIES
        FIXTURES_REQUIRED "prism_parity_mtlx_document_colorspace;prism_mtlx_document_colorspace_tagged")
    prism_add_parity_fixture(NAME cornell_box SCENE assets/scenes/CornellBox.usda)
    prism_add_parity_fixture(NAME quad_test SCENE assets/scenes/QuadTest.usda)
    prism_add_parity_fixture(NAME in_one_weekend SCENE assets/scenes/InOneWeekend.usda)
    # The other sample scenes, when they are fetched (cmake/PrismSamples.cmake): both loaders agree and the picture
    # is not black.
    set(_samples)
    foreach(_sample "YarnSpiral:/World/Wide" "Cloud:/World/Inside" "GlassMugOfBeads:/World/Camera"
            "Dandelions:/World/Main" "BackdropToys:/World/Camera" "BackdropWalls:/World/Camera")
        string(REGEX REPLACE ":.*" "" _name "${_sample}")
        if(_name IN_LIST PRISM_SAMPLES AND (PRISM_ENABLE_OPENVDB OR NOT _name STREQUAL "Cloud"))
            list(APPEND _samples "${_sample}")
        endif()
    endforeach()
    foreach(_sample IN LISTS _samples)
        string(REPLACE ":" ";" _sample "${_sample}")
        list(GET _sample 0 _name)
        list(GET _sample 1 _camera)
        # Rounding sends a few long paths through the glass another way in each loader.
        set(_arguments)
        if(_name STREQUAL "GlassMugOfBeads")
            set(_arguments ARGS --max-depth 4)
        elseif(_name STREQUAL "YarnSpiral")
            # The same between the fibres. prism_hydra_render sets the exposure to 0 without the option.
            set(_arguments ARGS --max-depth 1 --exposure 0.5)
        elseif(_name STREQUAL "Cloud")
            # The scene turns the denoiser on for the command line. Without it single pixels are noise at so few
            # samples, as between two seeds; the mean agrees.
            set(_arguments TOLERANCE 0.6 MEAN_TOLERANCE 0.01 CLI_ARGS --denoise none)
        elseif(_name STREQUAL "Dandelions")
            # The exposure and the denoiser of the scene, as above.
            set(_arguments ARGS --exposure 1.15 CLI_ARGS --denoise none)
        endif()
        prism_add_parity_fixture(NAME sample_${_name} SCENE external/samples/scenes/${_name}/${_name}.usda
            CAMERA ${_camera} NO_DOME ${_arguments})
        add_test(NAME prism_sample_${_name}_not_black
            COMMAND prism_compare_images "${prism_parity_sample_${_name}_dir}/cli/image.exr"
                --expect-mean 0 --mean-tolerance 1000 --min-peak 0.05)
        set_tests_properties(prism_sample_${_name}_not_black PROPERTIES FIXTURES_REQUIRED prism_parity_sample_${_name})
    endforeach()

    # The sample materials, on the shaderball. The mean of an area inside the ball, left of its opening, is the
    # material's own: the ball without the material and the background alone are far from it.
    set(_prism_sample_material_means "open_pbr_car_paint|0.235")
    foreach(_name IN LISTS PRISM_SAMPLE_MATERIALS)
        set(_image "${CMAKE_BINARY_DIR}/sample_materials/${_name}.exr")
        add_test(NAME prism_sample_material_${_name}
            COMMAND PrismRT --material "${PRISM_SAMPLES_ROOT}/materials/${_name}/${_name}.mtlx" --width 64 --height 64
                --spp 16 --seed 7 ${_prism_fixed_sampling} --device cpu --output "${_image}")
        set_tests_properties(prism_sample_material_${_name} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1"
            FAIL_REGULAR_EXPRESSION "error material" FIXTURES_SETUP prism_sample_material_${_name})
        set(_mean 0)
        set(_tolerance 1000)
        foreach(_case IN LISTS _prism_sample_material_means)
            if(_case MATCHES "^${_name}\\|(.+)$")
                set(_mean "${CMAKE_MATCH_1}")
                set(_tolerance 0.05)
            endif()
        endforeach()
        if(_mean EQUAL 0)
            message(WARNING "No expected mean for the sample material ${_name} (cmake/PrismRenderTests.cmake)")
        endif()
        add_test(NAME prism_sample_material_${_name}_on_ball
            COMMAND prism_compare_images "${_image}" --expect-mean ${_mean} --mean-tolerance ${_tolerance}
                --min-peak 0.05 --crop 11 11 20 27)
        set_tests_properties(prism_sample_material_${_name}_on_ball PROPERTIES
            FIXTURES_REQUIRED prism_sample_material_${_name})
    endforeach()

    # Nested dielectrics: each
    # fixture's central pixels against the analytic radiance of its layers
    # (tests/unit/materials/nested_dielectrics.py), both loaders, and the Vulkan device
    # against the CPU. Before nesting, glass in water rendered 0.83/0.79/0.69;
    # the 0.2 mm air gap needs ray origins closer than the old 1 mm tnear.
    add_executable(prism_nested_dielectrics_test tests/unit/materials/nested_dielectrics.cpp)
    target_link_libraries(prism_nested_dielectrics_test PRIVATE OpenImageIO::OpenImageIO)
    set(_prism_nested_dir "${CMAKE_BINARY_DIR}/nested_dielectrics")
    set(_prism_nested_cases
        "nested_glass_in_water|0.73629|0.74971|0.67331"
        "nested_liquid_overlap|0.73496|0.74509|0.66557"
        "nested_air_gap|0.72524|0.74901|0.68177"
        "nested_glass_in_water_varying|0.73629|0.74971|0.67331")
    foreach(_case IN LISTS _prism_nested_cases)
        string(REPLACE "|" ";" _fields "${_case}")
        list(GET _fields 0 _name)
        list(SUBLIST _fields 1 3 _expected)
        add_test(NAME prism_${_name}_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_name}.usda"
                --camera /World/Camera --width 64 --height 64 --spp 256 ${_prism_fixed_sampling} --seed 0
                --device cpu --max-depth 64 --max-sample-radiance 0 --max-indirect-radiance 0 --working-space lin_rec709
                --output "${_prism_nested_dir}/${_name}.exr")
        set_tests_properties(prism_${_name}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_${_name})
        add_test(NAME prism_${_name}_analytic
            COMMAND prism_nested_dielectrics_test "${_prism_nested_dir}/${_name}.exr" ${_expected} 0.01)
        set_tests_properties(prism_${_name}_analytic PROPERTIES FIXTURES_REQUIRED prism_${_name})
    endforeach()
    # The water and glass of nested_glass_in_water_varying.usda transmit
    # everywhere but at the point the load-time probes evaluate: they still
    # bound interiors, and the GPU shaders keep nested dielectrics. The GPU
    # loop below renders it through both forms; the callable variant matters:
    # its raygen shader is the one compiled with the single medium when no
    # material may bound an interior.
    prism_add_parity_fixture(NAME nested_dielectrics SCENE tests/hydra/fixtures/nested_glass_in_water.usda
        SPP 64 TOLERANCE 0.05 ARGS --working-space lin_rec709
        CLI_ARGS --max-sample-radiance 0 --max-indirect-radiance 0 HYDRA_ARGS --sample-clamp 0 --indirect-clamp 0)
    if(PRISM_ENABLE_VULKAN)
        prism_add_parity_fixture(NAME nested_dielectrics_vulkan SCENE tests/hydra/fixtures/nested_liquid_overlap.usda
            SPP 64 TOLERANCE 0.05 ARGS --working-space lin_rec709
            CLI_ARGS --max-sample-radiance 0 --max-indirect-radiance 0 HYDRA_ARGS --sample-clamp 0 --indirect-clamp 0 CLI_DEVICE vulkan)
    endif()
    # The same fixtures on each GPU device, through its compute kernel and
    # its callable programs: both compile the nested-dielectric stack for
    # materials that bound an interior and the single medium otherwise
    # (PRISM_NESTED_DIELECTRICS, put before the integrator's headers).
    set(_prism_nested_gpu_devices "")
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_nested_gpu_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_nested_gpu_devices metal)
    endif()
    foreach(_device IN LISTS _prism_nested_gpu_devices)
        string(TOUPPER "${_device}" _upper)
        foreach(_case IN LISTS _prism_nested_cases)
            string(REPLACE "|" ";" _fields "${_case}")
            list(GET _fields 0 _name)
            list(SUBLIST _fields 1 3 _expected)
            foreach(_variant "kernel;0" "callables;1")
                list(GET _variant 0 _form)
                list(GET _variant 1 _callables)
                set(_test prism_${_name}_${_device}_${_form})
                add_test(NAME ${_test}_render
                    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_name}.usda"
                        --camera /World/Camera --width 64 --height 64 --spp 256 ${_prism_fixed_sampling} --seed 0
                        --device ${_device} --max-depth 64 --max-sample-radiance 0 --max-indirect-radiance 0
                        --working-space lin_rec709 --no-progress
                        --output "${_prism_nested_dir}/${_name}_${_device}_${_form}.exr")
                set_tests_properties(${_test}_render PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_nested_dir}/cache_${_device}_${_form};PRISM_${_upper}_CALLABLES=${_callables}"
                    FIXTURES_SETUP ${_test}
                    FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
                add_test(NAME ${_test}_analytic
                    COMMAND prism_nested_dielectrics_test "${_prism_nested_dir}/${_name}_${_device}_${_form}.exr"
                        ${_expected} 0.01)
                set_tests_properties(${_test}_analytic PROPERTIES FIXTURES_REQUIRED ${_test})
            endforeach()
        endforeach()
    endforeach()

    # Motion blur (docs/motion_blur.md) at time 1 with each camera's shutter:
    # transforms (translation, rotation, an analytic sphere), the camera,
    # time-sampled points (and a refined subdivision surface), velocities and
    # accelerations, PointInstancer positions, velocities and angular
    # velocities, UsdSkel skinning at each step, transforms of curves, and faces that collapse or
    # turn concave at one step only.
    foreach(_motion transform camera deform velocity instancer skel curves face_cuts)
        prism_add_parity_fixture(NAME motion_${_motion} SCENE tests/hydra/fixtures/motion_${_motion}.usda
            SPP 32 ARGS --time 1)
    endforeach()
    set_tests_properties(prism_parity_motion_curves_cli prism_parity_motion_curves_hydra PROPERTIES
        FAIL_REGULAR_EXPRESSION "the deformation of curves is not motion-blurred")
    # Moving lights sampled at each path's time (docs/motion_blur.md): UsdLux lights moved by their transforms (a parent's too, a
    # shaped light), and emissive meshes that move and deform. The loaders
    # order lights differently, so the parity is within the noise (0.064 and
    # 0.016 normalized RMSE at 64 samples, 0.081 and 0.099 between two seeds)
    # and the mean agrees, as for the lights fixture.
    foreach(_motion light instanced_light emitter)
        prism_add_parity_fixture(NAME motion_${_motion} SCENE tests/hydra/fixtures/motion_${_motion}.usda NO_DOME
            SPP 64 TOLERANCE 0.1 MEAN_TOLERANCE 0.01 ARGS --time 1)
    endforeach()
    # Motion blur off renders the frame time's instant bit for bit, whichever
    # way it is off: each motion fixture against its instant without motion
    # (motion_*_static.usda), with --motion-blur false (CLI, Hydra's
    # prism:geometry:motionBlur), a closed and a zero-length shutter (CLI), no shutter
    # authored, and the render settings' disableMotionBlur (CLI and Hydra).
    set(_prism_motion_off_dir "${CMAKE_BINARY_DIR}/motion_off")
    set(_prism_motion_off_env "${_prism_test_environment};PRISM_DEVICE=cpu;PRISM_DISABLE_VULKAN=1")
    set(_prism_motion_off_args --width 32 --height 32 --spp 4 --device cpu --seed 0 --time 1 ${_prism_fixed_sampling})
    function(_prism_motion_off name scene)
        set(_out "${_prism_motion_off_dir}/${name}")
        set(_fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures")
        add_test(NAME prism_motion_off_${name}_cli_reference
            COMMAND PrismRT --scene "${_fixtures}/${scene}_static.usda" --camera /World/Camera ${_prism_motion_off_args}
                --output "${_out}/cli_reference.exr")
        add_test(NAME prism_motion_off_${name}_hydra_reference
            COMMAND prism_hydra_render "${_fixtures}/${scene}_static.usda" /World/Camera "${_out}/hydra_reference.exr"
                32 32 4 --seed 0 --time 1 ${_prism_fixed_sampling})
        set_tests_properties(prism_motion_off_${name}_cli_reference prism_motion_off_${name}_hydra_reference
            PROPERTIES ENVIRONMENT "${_prism_motion_off_env}" FIXTURES_SETUP prism_motion_off_${name})
        set(_cases ${ARGN})
        foreach(_case IN LISTS _cases)
            # <label>:<cli|hydra>:<scene file>:<options separated by +>
            string(REPLACE ":" ";" _parts "${_case}")
            list(GET _parts 0 _label)
            list(GET _parts 1 _front)
            list(GET _parts 2 _file)
            list(LENGTH _parts _count)
            set(_options "")
            if(_count GREATER 3)
                list(GET _parts 3 _options)
                string(REPLACE "+" ";" _options "${_options}")
            endif()
            if(_front STREQUAL "cli")
                add_test(NAME prism_motion_off_${name}_${_label}_render
                    COMMAND PrismRT --scene "${_fixtures}/${_file}" --camera /World/Camera ${_prism_motion_off_args}
                        ${_options} --output "${_out}/${_label}.exr")
            else()
                add_test(NAME prism_motion_off_${name}_${_label}_render
                    COMMAND prism_hydra_render "${_fixtures}/${_file}" /World/Camera "${_out}/${_label}.exr"
                        32 32 4 --seed 0 --time 1 ${_prism_fixed_sampling} ${_options})
            endif()
            set_tests_properties(prism_motion_off_${name}_${_label}_render PROPERTIES
                ENVIRONMENT "${_prism_motion_off_env}" FIXTURES_SETUP prism_motion_off_${name}_${_label})
            add_test(NAME prism_motion_off_${name}_${_label}_exact
                COMMAND prism_compare_images "${_out}/${_front}_reference.exr" "${_out}/${_label}.exr" --exact)
            set_tests_properties(prism_motion_off_${name}_${_label}_exact PROPERTIES
                FIXTURES_REQUIRED "prism_motion_off_${name};prism_motion_off_${name}_${_label}")
        endforeach()
    endfunction()
    foreach(_motion transform camera deform velocity instancer skel curves light emitter)
        _prism_motion_off(${_motion} motion_${_motion}
            cli_flag:cli:motion_${_motion}.usda:--motion-blur+false
            cli_closed:cli:motion_${_motion}.usda:--shutter+0,0
            cli_zero_length:cli:motion_${_motion}.usda:--shutter+0.5,0.5
            hydra_flag:hydra:motion_${_motion}.usda:--motion-blur+false)
    endforeach()
    _prism_motion_off(transform_unauthored motion_transform
        cli_no_shutter:cli:motion_transform_noshutter.usda
        hydra_no_shutter:hydra:motion_transform_noshutter.usda
        cli_disabled:cli:motion_transform_disabled.usda
        hydra_disabled:hydra:motion_transform_disabled.usda)
    # Deforming curves (time-sampled points, velocities) stay at the frame
    # time: the image with motion blur is the one without, with a warning.
    foreach(_deform IN ITEMS deform velocity)
        set(_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/motion_curves_${_deform}.usda")
        set(_out "${CMAKE_BINARY_DIR}/motion_curves/${_deform}")
        set(_prefix prism_motion_curves_${_deform})
        foreach(_blur IN ITEMS true false)
            add_test(NAME ${_prefix}_cli_${_blur}
                COMMAND PrismRT --scene "${_scene}" --camera /World/Camera ${_prism_motion_off_args} --motion-blur ${_blur}
                    --output "${_out}/cli_${_blur}.exr")
            add_test(NAME ${_prefix}_hydra_${_blur}
                COMMAND prism_hydra_render "${_scene}" /World/Camera "${_out}/hydra_${_blur}.exr"
                    32 32 4 --seed 0 --time 1 ${_prism_fixed_sampling} --motion-blur ${_blur})
        endforeach()
        set_tests_properties(${_prefix}_cli_true ${_prefix}_hydra_true PROPERTIES
            PASS_REGULAR_EXPRESSION "the deformation of curves is not motion-blurred")
        set_tests_properties(${_prefix}_cli_false ${_prefix}_hydra_false PROPERTIES
            FAIL_REGULAR_EXPRESSION "the deformation of curves is not motion-blurred")
        set_tests_properties(${_prefix}_cli_true ${_prefix}_cli_false ${_prefix}_hydra_true ${_prefix}_hydra_false
            PROPERTIES ENVIRONMENT "${_prism_motion_off_env}" FIXTURES_SETUP ${_prefix})
        foreach(_frontend IN ITEMS cli hydra)
            add_test(NAME ${_prefix}_${_frontend}_exact
                COMMAND prism_compare_images "${_out}/${_frontend}_true.exr" "${_out}/${_frontend}_false.exr" --exact)
            set_tests_properties(${_prefix}_${_frontend}_exact PROPERTIES FIXTURES_REQUIRED ${_prefix})
        endforeach()
    endforeach()
    # The same curves hidden, by purpose and by visibility: no warning.
    set(_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/motion_curves_hidden.usda")
    add_test(NAME prism_motion_curves_hidden_cli
        COMMAND PrismRT --scene "${_scene}" --camera /World/Camera ${_prism_motion_off_args} --motion-blur true
            --output "${CMAKE_BINARY_DIR}/motion_curves/hidden_cli.exr")
    add_test(NAME prism_motion_curves_hidden_hydra
        COMMAND prism_hydra_render "${_scene}" /World/Camera "${CMAKE_BINARY_DIR}/motion_curves/hidden_hydra.exr"
            32 32 4 --seed 0 --time 1 ${_prism_fixed_sampling} --motion-blur true)
    set_tests_properties(prism_motion_curves_hidden_cli prism_motion_curves_hidden_hydra PROPERTIES
        ENVIRONMENT "${_prism_motion_off_env}"
        FAIL_REGULAR_EXPRESSION "the deformation of curves is not motion-blurred")
    # GPU motion blur (docs/motion_blur.md): each fixture on each GPU device against the CPU device with
    # PRISM_MOTION_TIME=pass (the same estimator: every pixel of a sample index
    # at one instant) at the noise floor, against the CPU's per-sample times at
    # a high sample count, and with motion blur off bit for bit against its
    # instant without motion on that device.
    set(_prism_motion_gpu_devices "")
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_motion_gpu_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_motion_gpu_devices metal)
    endif()
    foreach(_device IN LISTS _prism_motion_gpu_devices)
        set(_prism_motion_gpu_dir "${CMAKE_BINARY_DIR}/motion_${_device}")
        set(_prism_motion_gpu_args --camera /World/Camera --width 64 --height 64 --seed 0 --time 1 ${_prism_fixed_sampling})
        # name|pass tolerance|converged tolerance. Measured on one desktop GPU:
        # against the pass mode 3e-7, 4e-5, 1e-7, 0.0055, 0.0006 normalized
        # RMSE (two seeds of the pass mode: 0.023, 0.024, 0.076, 0.081,
        # 0.027); at 1024 samples against the per-sample CPU 0.0042, 0.0028,
        # 0.024, 0.010, 0.0072. Curves: 1.2e-5 and 0.0046.
        foreach(_case IN ITEMS "transform|0.01|0.01" "deform|0.01|0.01" "emitter|0.02|0.05" "light|0.02|0.03"
                               "quad|0.01|0.02" "curves|0.02|0.02")
            string(REPLACE "|" ";" _fields "${_case}")
            list(GET _fields 0 _name)
            list(GET _fields 1 _pass_tolerance)
            list(GET _fields 2 _converged_tolerance)
            set(_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/motion_${_name}.usda")
            set(_out "${_prism_motion_gpu_dir}/${_name}")
            set(_prefix prism_motion_${_name}_${_device})
            add_test(NAME ${_prefix}_cpu_pass
                COMMAND PrismRT --scene "${_scene}" ${_prism_motion_gpu_args} --spp 64 --device cpu
                    --output "${_out}/cpu_pass.exr")
            set_tests_properties(${_prefix}_cpu_pass PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_MOTION_TIME=pass" FIXTURES_SETUP ${_prefix})
            add_test(NAME ${_prefix}_render
                COMMAND PrismRT --scene "${_scene}" ${_prism_motion_gpu_args} --spp 64 --device ${_device}
                    --output "${_out}/${_device}.exr")
            add_test(NAME ${_prefix}_cpu_converged
                COMMAND PrismRT --scene "${_scene}" ${_prism_motion_gpu_args} --spp 1024 --device cpu
                    --output "${_out}/cpu_1024.exr")
            add_test(NAME ${_prefix}_render_converged
                COMMAND PrismRT --scene "${_scene}" ${_prism_motion_gpu_args} --spp 1024 --device ${_device}
                    --output "${_out}/${_device}_1024.exr")
            add_test(NAME ${_prefix}_off_render
                COMMAND PrismRT --scene "${_scene}" ${_prism_motion_gpu_args} --spp 4 --device ${_device} --motion-blur false
                    --output "${_out}/${_device}_off.exr")
            add_test(NAME ${_prefix}_off_reference
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/motion_${_name}_static.usda"
                    ${_prism_motion_gpu_args} --spp 4 --device ${_device} --output "${_out}/${_device}_static.exr")
            foreach(_render render render_converged cpu_converged off_render off_reference)
                set_tests_properties(${_prefix}_${_render} PROPERTIES
                    ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP ${_prefix}
                    FAIL_REGULAR_EXPRESSION "cannot render the scene on the GPU;does not render motion blur")
            endforeach()
            add_test(NAME ${_prefix}_parity
                COMMAND prism_compare_images "${_out}/cpu_pass.exr" "${_out}/${_device}.exr"
                    --tolerance ${_pass_tolerance} --mean-tolerance 0.01)
            add_test(NAME ${_prefix}_converged
                COMMAND prism_compare_images "${_out}/cpu_1024.exr" "${_out}/${_device}_1024.exr"
                    --tolerance ${_converged_tolerance} --mean-tolerance 0.01)
            add_test(NAME ${_prefix}_off_exact
                COMMAND prism_compare_images "${_out}/${_device}_off.exr" "${_out}/${_device}_static.exr" --exact)
            set_tests_properties(${_prefix}_parity ${_prefix}_converged ${_prefix}_off_exact
                PROPERTIES FIXTURES_REQUIRED ${_prefix})
        endforeach()
        # One GPU device: blur off, on, off; the last render is the first.
        add_test(NAME prism_motion_restore_${_device}_test COMMAND prism_motion_render_test --${_device}-restore)
        set_tests_properties(prism_motion_restore_${_device}_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
        # Both loaders on the GPU device: the CLI's image mode against the
        # delegate's progressive passes (each a sample index at its instant).
        foreach(_motion transform emitter)
            set(_dome)
            if(_motion STREQUAL "emitter")
                set(_dome NO_DOME)
            endif()
            prism_add_parity_fixture(NAME motion_${_motion}_${_device} SCENE tests/hydra/fixtures/motion_${_motion}.usda ${_dome}
                SPP 64 TOLERANCE 0.1 MEAN_TOLERANCE 0.01 ARGS --time 1 CLI_DEVICE ${_device} ENV PRISM_DEVICE=${_device})
        endforeach()
    endforeach()
    # The memory of the steps (docs/motion_blur.md),
    # by the layer's report: rigidly moving meshes (a baked translation and
    # rotation, a sphere) make no vertex copies, two steps each; a mesh moved
    # by velocities keeps positions only (its normals and tangents do not
    # move).
    add_test(NAME prism_motion_steps_rigid_no_copies
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/motion_transform.usda" --camera /World/Camera
            --width 16 --height 16 --spp 1 --device cpu --seed 0 --time 1 ${_prism_fixed_sampling}
            --output "${_prism_motion_off_dir}/steps_rigid.exr")
    set_tests_properties(prism_motion_steps_rigid_no_copies PROPERTIES ENVIRONMENT "${_prism_motion_off_env}"
        PASS_REGULAR_EXPRESSION "3 moving placement\\(s\\) \\(3 with 2 steps\\), 0 deformed prototype\\(s\\), 0 moving light\\(s\\); steps hold transforms [0-9.]+ [KMi]*B, vertices 0 B, normals 0 B, tangents 0 B, spheres 0 B")
    add_test(NAME prism_motion_steps_velocity_positions_only
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/motion_velocity.usda" --camera /World/Camera
            --width 16 --height 16 --spp 1 --device cpu --seed 0 --time 1 ${_prism_fixed_sampling}
            --output "${_prism_motion_off_dir}/steps_velocity.exr")
    set_tests_properties(prism_motion_steps_velocity_positions_only PROPERTIES ENVIRONMENT "${_prism_motion_off_env}"
        PASS_REGULAR_EXPRESSION "\\(1 with 2 steps, 1 with 8 steps\\), 2 deformed prototype\\(s\\), 0 moving light\\(s\\); steps hold transforms 0 B, vertices 480 B, normals 0 B, tangents 0 B")
    # A sheet that is flat at the frame's time and bends over the shutter deforms, as the refined cube
    # beside it does.
    add_test(NAME prism_motion_steps_flat_sheet
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/motion_deform.usda" --camera /World/Camera
            --width 16 --height 16 --spp 1 --device cpu --seed 0 --time 1 ${_prism_fixed_sampling}
            --output "${_prism_motion_off_dir}/steps_flat_sheet.exr")
    set_tests_properties(prism_motion_steps_flat_sheet PROPERTIES ENVIRONMENT "${_prism_motion_off_env}"
        PASS_REGULAR_EXPRESSION "2 deformed prototype\\(s\\)")

    # The material preview (docs/material_preview.md). The shipped stage with
    # a .mtlx bound in USD renders alike in both loaders, and the CLI's
    # --material render of the same document (bound at load time) matches
    # it; a stored reference catches changes to the preview itself.
    # Five rect lights: the loaders order them differently, so the parity is
    # within the noise (0.037 normalized RMSE at 0.089 between two seeds) and
    # the mean agrees (0.0007), as for the lights fixture.
    # In ACEScg, the working space the stored reference was rendered in.
    set(_prism_preview_args --seed 7 --working-space acescg)
    prism_add_parity_fixture(NAME material_preview SCENE tests/hydra/fixtures/material_preview.usda
        CAMERA /standard_shader_ball_scene/camera SPP 64 TOLERANCE 0.1 MEAN_TOLERANCE 0.01
        ARGS ${_prism_preview_args})
    set(_prism_preview_out "${CMAKE_BINARY_DIR}/material_preview")
    set(_prism_preview_fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/material_preview")
    set(_prism_preview_env ${_prism_test_environment} PRISM_DISABLE_VULKAN=1)
    add_test(NAME prism_material_preview_render
        COMMAND PrismRT --material "${CMAKE_CURRENT_SOURCE_DIR}/assets/materials/standard_surface_marble_solid.mtlx"
            --width 64 --height 64 --spp 64 ${_prism_preview_args} ${_prism_fixed_sampling} --device cpu
            --output "${_prism_preview_out}/marble.exr")
    set_tests_properties(prism_material_preview_render PROPERTIES
        ENVIRONMENT "${_prism_preview_env}" FIXTURES_SETUP prism_material_preview)
    # The stage's material comes through usdMtlx and the material service,
    # --material's through MaterialDesc; both read the document's
    # colorspace="lin_rec709" (src/usd/mtlx_color_space.h) and agree to 3.5e-6
    # normalized RMSE (7.5e-8 mean). Before that fix the stage lost the
    # document colour space: 0.006 (0.0005 mean) here, 0.20 for
    # two_materials.mtlx's red; see docs/material_preview.md.
    add_test(NAME prism_material_preview_matches_stage
        COMMAND prism_compare_images "${prism_parity_material_preview_dir}/cli/image.exr"
            "${_prism_preview_out}/marble.exr" --tolerance 0.0001 --mean-tolerance 0.0001)
    set_tests_properties(prism_material_preview_matches_stage PROPERTIES
        FIXTURES_REQUIRED "prism_material_preview;prism_parity_material_preview")
    # Noise floor: two seeds differ by 0.089 normalized RMSE and 0.002 mean
    # luminance; another material (two_materials.mtlx's blue) by 0.34 and 0.24.
    add_test(NAME prism_material_preview_reference
        COMMAND prism_compare_images "${_prism_preview_fixtures}/reference_marble.exr"
            "${_prism_preview_out}/marble.exr" --tolerance 0.15 --mean-tolerance 0.01)
    set_tests_properties(prism_material_preview_reference PROPERTIES FIXTURES_REQUIRED prism_material_preview)
    # Error cases: a missing document, a material the document does not
    # have, options that do not apply; a document with several materials
    # and no --material-name previews the first.
    # Each test writes its own image: tests may run at the same time.
    set(_prism_preview_quick --width 8 --height 8 --spp 1 ${_prism_fixed_sampling} --device cpu)
    add_test(NAME prism_material_preview_missing_file
        COMMAND PrismRT --material "${_prism_preview_fixtures}/missing.mtlx" ${_prism_preview_quick} --output "${_prism_preview_out}/missing_file.exr")
    set_tests_properties(prism_material_preview_missing_file PROPERTIES ENVIRONMENT "${_prism_preview_env}"
        PASS_REGULAR_EXPRESSION "PrismRT: MaterialX document '.*missing.mtlx' does not exist")
    add_test(NAME prism_material_preview_unknown_name
        COMMAND PrismRT --material "${_prism_preview_fixtures}/two_materials.mtlx" --material-name green
            ${_prism_preview_quick} --output "${_prism_preview_out}/unknown_name.exr")
    set_tests_properties(prism_material_preview_unknown_name PROPERTIES ENVIRONMENT "${_prism_preview_env}"
        PASS_REGULAR_EXPRESSION "has no material 'green' \\(its materials: red, blue\\)")
    add_test(NAME prism_material_preview_scene_conflict
        COMMAND PrismRT --material "${_prism_preview_fixtures}/two_materials.mtlx"
            --scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda" ${_prism_preview_quick} --output "${_prism_preview_out}/scene_conflict.exr")
    set_tests_properties(prism_material_preview_scene_conflict PROPERTIES ENVIRONMENT "${_prism_preview_env}"
        PASS_REGULAR_EXPRESSION "--scene does not apply")
    add_test(NAME prism_material_preview_first_material
        COMMAND PrismRT --material "${_prism_preview_fixtures}/two_materials.mtlx" ${_prism_preview_quick} --output "${_prism_preview_out}/first_material.exr")
    set_tests_properties(prism_material_preview_first_material PROPERTIES ENVIRONMENT "${_prism_preview_env}"
        PASS_REGULAR_EXPRESSION "Material: red of .*two_materials.mtlx \\(the first of 2: red blue")
    # A material of a .mtl file: the exported MaterialX document renders the
    # same image, its maps found through "../" from where it was written.
    set(_prism_preview_mtl "${CMAKE_CURRENT_SOURCE_DIR}/tests/obj/textured.mtl")
    add_test(NAME prism_material_preview_mtl_render
        COMMAND PrismRT --material "${_prism_preview_mtl}" --material-name checker
            --export-mtlx "${_prism_preview_out}/mtl/export.mtlx" --width 64 --height 64 --spp 16
            ${_prism_preview_args} ${_prism_fixed_sampling} --device cpu --strict
            --output "${_prism_preview_out}/mtl.exr")
    set_tests_properties(prism_material_preview_mtl_render PROPERTIES
        ENVIRONMENT "${_prism_preview_env}" FIXTURES_SETUP prism_material_preview_mtl)
    add_test(NAME prism_material_preview_mtl_export_render
        COMMAND PrismRT --material "${_prism_preview_out}/mtl/export.mtlx" --width 64 --height 64 --spp 16
            ${_prism_preview_args} ${_prism_fixed_sampling} --device cpu --strict
            --output "${_prism_preview_out}/mtl_export.exr")
    set_tests_properties(prism_material_preview_mtl_export_render PROPERTIES ENVIRONMENT "${_prism_preview_env}"
        FIXTURES_REQUIRED prism_material_preview_mtl FIXTURES_SETUP prism_material_preview_mtl_export)
    add_test(NAME prism_material_preview_mtl_export
        COMMAND prism_compare_images "${_prism_preview_out}/mtl.exr" "${_prism_preview_out}/mtl_export.exr" --exact)
    set_tests_properties(prism_material_preview_mtl_export PROPERTIES
        FIXTURES_REQUIRED "prism_material_preview_mtl;prism_material_preview_mtl_export")
    add_test(NAME prism_material_preview_mtl_first_material
        COMMAND PrismRT --material "${_prism_preview_mtl}" ${_prism_preview_quick} --output "${_prism_preview_out}/mtl_first_material.exr")
    set_tests_properties(prism_material_preview_mtl_first_material PROPERTIES ENVIRONMENT "${_prism_preview_env}"
        PASS_REGULAR_EXPRESSION "Material: checker of .*textured.mtl \\(the first of 4: checker cutout bumped normal")
    add_test(NAME prism_material_preview_mtl_unknown_name
        COMMAND PrismRT --material "${_prism_preview_mtl}" --material-name green ${_prism_preview_quick} --output "${_prism_preview_out}/mtl_unknown_name.exr")
    set_tests_properties(prism_material_preview_mtl_unknown_name PROPERTIES ENVIRONMENT "${_prism_preview_env}"
        PASS_REGULAR_EXPRESSION "has no material 'green' \\(its materials: checker, cutout, bumped, normal\\)")
    add_test(NAME prism_material_preview_mtl_missing_file
        COMMAND PrismRT --material "${_prism_preview_fixtures}/missing.mtl" ${_prism_preview_quick} --output "${_prism_preview_out}/mtl_missing_file.exr")
    set_tests_properties(prism_material_preview_mtl_missing_file PROPERTIES ENVIRONMENT "${_prism_preview_env}"
        PASS_REGULAR_EXPRESSION "PrismRT: MTL file '.*missing.mtl' does not exist")
    add_test(NAME prism_material_preview_mtl_export_of_mtlx
        COMMAND PrismRT --material "${_prism_preview_fixtures}/two_materials.mtlx"
            --export-mtlx "${_prism_preview_out}/unused.mtlx" ${_prism_preview_quick} --output "${_prism_preview_out}/mtl_export_of_mtlx.exr")
    set_tests_properties(prism_material_preview_mtl_export_of_mtlx PROPERTIES ENVIRONMENT "${_prism_preview_env}"
        PASS_REGULAR_EXPRESSION "only the material of a .mtl file can be exported")
    add_test(NAME prism_material_preview_mtl_export_name
        COMMAND PrismRT --material "${_prism_preview_out}/mtl/export.mtlx" --material-name checker ${_prism_preview_quick} --output "${_prism_preview_out}/mtl_export_name.exr")
    set_tests_properties(prism_material_preview_mtl_export_name PROPERTIES ENVIRONMENT "${_prism_preview_env}"
        FIXTURES_REQUIRED prism_material_preview_mtl PASS_REGULAR_EXPRESSION "Material: checker of .*export.mtlx")

    # The studio backdrop (--backdrop, prism:geometry:backdrop; docs/backdrop.md).
    # A Z-up stage with a mesh, an instanced mesh, a sphere and lights of its
    # own (a red sun, a green dome) that the backdrop replaces: both loaders
    # build the same backdrop, key light and dome from the same bounds.
    prism_add_parity_fixture(NAME backdrop SCENE tests/hydra/fixtures/backdrop.usda
        SPP 64 TOLERANCE 0.01 MEAN_TOLERANCE 0.001 ARGS --backdrop dark)
    prism_add_parity_fixture(NAME backdrop_light SCENE tests/hydra/fixtures/backdrop.usda
        SPP 64 TOLERANCE 0.01 MEAN_TOLERANCE 0.001 ARGS --backdrop light)
    # Turned about the up axis: the wall, key light and bounds frame turn alike.
    # The wall shape: the same floor under a flat wall in a sharp corner.
    prism_add_parity_fixture(NAME backdrop_wall SCENE tests/hydra/fixtures/backdrop.usda
        SPP 64 TOLERANCE 0.01 MEAN_TOLERANCE 0.001 ARGS --backdrop light --backdrop-shape wall)
    # Light bounced to the backdrop without the subject's colour.
    prism_add_parity_fixture(NAME backdrop_neutral SCENE tests/hydra/fixtures/backdrop.usda
        SPP 64 TOLERANCE 0.005 MEAN_TOLERANCE 0.001 ARGS --backdrop light --backdrop-light-bounce neutral)
    prism_add_parity_fixture(NAME backdrop_turned SCENE tests/hydra/fixtures/backdrop.usda
        SPP 64 TOLERANCE 0.005 MEAN_TOLERANCE 0.001 ARGS --backdrop light --backdrop-azimuth 45)
    # Shadow catchers: by an inherited primvar, per instance, on a native
    # instance and on a sphere; a backdrop takes their place.
    prism_add_parity_fixture(NAME shadow_catcher SCENE tests/hydra/fixtures/shadow_catcher.usda SPP 64)
    # With motion blur: objects that move over a catcher, and a moving one.
    prism_add_parity_fixture(NAME motion_shadow_catcher SCENE tests/hydra/fixtures/motion_shadow_catcher.usda
        SPP 64 ARGS --time 1)
    # The shadow in the alpha: under a dome hidden from the camera, and in a
    # render product of a scene without a dome, with a lamp before the catcher.
    prism_add_parity_fixture(NAME shadow_catcher_alpha SCENE tests/hydra/fixtures/shadow_catcher.usda
        SPP 64 LAYERS image.exr:A CLI_ARGS --dome-camera-visibility false HYDRA_ARGS --hide-dome-background)
    prism_add_parity_fixture(NAME shadow_catcher_product SCENE tests/hydra/fixtures/shadow_catcher_product.usda
        PRODUCTS shadow_catcher_product.exr LAYERS shadow_catcher_product.exr:A)
    # The transparent background from the render settings: glass on a catcher.
    prism_add_parity_fixture(NAME transparent_background SCENE tests/hydra/fixtures/transparent_background.usda
        PRODUCTS transparent_background.exr LAYERS transparent_background.exr:A)
    # A JPEG has no alpha: its glass is the one of a render with a visible dome.
    set(_output "${CMAKE_BINARY_DIR}/parity/transparent_background")
    foreach(_visible true false)
        add_test(NAME prism_transparent_background_jpeg_${_visible}
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/transparent_background.usda"
                --camera-position -0.6,0.41,1.2 --camera-target -0.6,0.41,0.3 --vfov 20 --width 32 --height 32 --spp 16
                --device cpu --dome-camera-visibility ${_visible} --output "${_output}/visible_${_visible}.jpg")
        set_tests_properties(prism_transparent_background_jpeg_${_visible} PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP transparent_background_jpeg)
    endforeach()
    add_test(NAME prism_transparent_background_jpeg_match
        COMMAND prism_compare_images "${_output}/visible_true.jpg" "${_output}/visible_false.jpg" --exact)
    set_tests_properties(prism_transparent_background_jpeg_match PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" FIXTURES_REQUIRED transparent_background_jpeg)
    add_test(NAME prism_shadow_catcher_jpeg_warning
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/shadow_catcher_product.usda"
            --camera /World/Camera --width 16 --height 16 --spp 1 --device cpu
            --output "${CMAKE_BINARY_DIR}/parity/shadow_catcher_product/image.jpg")
    set_tests_properties(prism_shadow_catcher_jpeg_warning PROPERTIES ENVIRONMENT "${_prism_test_environment}"
        PASS_REGULAR_EXPRESSION "transparent parts are black in .*image.jpg")
    # A constant array that a prototype inherits: both loaders name its prim. A
    # prototype outside the instancer doesn't inherit it: no warning.
    foreach(_case constant_array outside_prototype)
        set(_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/shadow_catcher_${_case}.usda")
        set(_output "${CMAKE_BINARY_DIR}/parity/shadow_catcher_${_case}")
        add_test(NAME prism_shadow_catcher_${_case}_cli
            COMMAND PrismRT --scene "${_scene}" --camera /World/Camera --width 16 --height 16 --spp 1 --device cpu
                --output "${_output}/cli.exr")
        add_test(NAME prism_shadow_catcher_${_case}_hydra
            COMMAND prism_hydra_render "${_scene}" /World/Camera "${_output}/hydra.exr" 16 16 1)
        set_tests_properties(prism_shadow_catcher_${_case}_cli prism_shadow_catcher_${_case}_hydra PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
    endforeach()
    set_tests_properties(prism_shadow_catcher_constant_array_cli prism_shadow_catcher_constant_array_hydra PROPERTIES
        PASS_REGULAR_EXPRESSION "shadowCatcher of </World/Tiles> has several values")
    set_tests_properties(prism_shadow_catcher_outside_prototype_cli prism_shadow_catcher_outside_prototype_hydra
        PROPERTIES FAIL_REGULAR_EXPRESSION "shadowCatcher")
    prism_add_parity_fixture(NAME backdrop_shadow_catcher SCENE tests/hydra/fixtures/shadow_catcher.usda
        SPP 64 TOLERANCE 0.01 MEAN_TOLERANCE 0.001 ARGS --backdrop light)
    prism_add_parity_fixture(NAME backdrop_azimuth SCENE tests/hydra/fixtures/backdrop.usda
        SPP 64 TOLERANCE 0.01 MEAN_TOLERANCE 0.001 ARGS --backdrop light --backdrop-azimuth 60)
    # A render camera on the wall's side at turn 0: both loaders turn the
    # backdrop's open side to it (a half turn), so the wall stays behind the
    # subject. The Hydra image also matches a stored reference: a wall in
    # front of the camera would fill it with flat grey.
    prism_add_parity_fixture(NAME backdrop_facing SCENE tests/hydra/fixtures/backdrop.usda
        CAMERA /World/BackCamera SPP 64 TOLERANCE 0.01 MEAN_TOLERANCE 0.001 ARGS --backdrop light)
    add_test(NAME prism_parity_backdrop_facing_reference
        COMMAND prism_compare_images "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/backdrop/facing.exr"
            "${prism_parity_backdrop_facing_dir}/hydra/image.exr" --tolerance 0.07 --mean-tolerance 0.002)
    set_tests_properties(prism_parity_backdrop_facing_reference PROPERTIES
        FIXTURES_REQUIRED prism_parity_backdrop_facing)
    if(PRISM_ENABLE_VULKAN)
        prism_add_parity_fixture(NAME backdrop_vulkan SCENE tests/hydra/fixtures/backdrop.usda
            SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 ARGS --backdrop light CLI_DEVICE vulkan)
    endif()
    foreach(_device IN LISTS _prism_curves_gpu_devices)
        prism_add_parity_fixture(NAME backdrop_neutral_${_device} SCENE tests/hydra/fixtures/backdrop.usda
            SPP 64 TOLERANCE 0.005 MEAN_TOLERANCE 0.001 ARGS --backdrop light --backdrop-light-bounce neutral
            CLI_DEVICE ${_device})
        # Long, thin triangles of the sweep that are not parallel to an axis:
        # rays leaving them must not meet them again.
        prism_add_parity_fixture(NAME backdrop_turned_${_device} SCENE tests/hydra/fixtures/backdrop.usda
            SPP 64 TOLERANCE 0.005 MEAN_TOLERANCE 0.001 ARGS --backdrop light --backdrop-azimuth 45
            CLI_DEVICE ${_device})
        prism_add_parity_fixture(NAME shadow_catcher_${_device} SCENE tests/hydra/fixtures/shadow_catcher.usda
            SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 CLI_DEVICE ${_device})
        prism_add_parity_fixture(NAME transparent_background_${_device}
            SCENE tests/hydra/fixtures/transparent_background.usda TOLERANCE 0.05 MEAN_TOLERANCE 0.01
            PRODUCTS transparent_background.exr LAYERS transparent_background.exr:A CLI_DEVICE ${_device})
        # One instant per sample index, the GPU devices' way (PRISM_MOTION_TIME).
        prism_add_parity_fixture(NAME motion_shadow_catcher_${_device} SCENE tests/hydra/fixtures/motion_shadow_catcher.usda
            SPP 64 ARGS --time 1 CLI_DEVICE ${_device} ENV PRISM_MOTION_TIME=pass)
    endforeach()
    # Curves that set the bounds: with widths, without (the default curve
    # width) and instanced.
    prism_add_parity_fixture(NAME backdrop_curves SCENE tests/hydra/fixtures/backdrop_curves.usda
        SPP 64 TOLERANCE 0.01 MEAN_TOLERANCE 0.001 ARGS --backdrop light)
    prism_add_parity_fixture(NAME backdrop_curves_default_width SCENE tests/hydra/fixtures/backdrop_curves.usda
        SPP 64 TOLERANCE 0.01 MEAN_TOLERANCE 0.001 ARGS --backdrop dark --default-curve-width 0.2)
    foreach(_device IN LISTS _prism_curves_gpu_devices)
        prism_add_parity_fixture(NAME backdrop_curves_${_device} SCENE tests/hydra/fixtures/backdrop_curves.usda
            SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 ARGS --backdrop light CLI_DEVICE ${_device})
    endforeach()
    # Each loader with its own framing camera: a stored reference per format
    # and style (USD's Z-up stage, glTF and OBJ Y up). Tolerances: twice the
    # difference between two seeds (normalized RMSE and mean luminance: USD
    # 0.024 and 0.0004, glTF 0.071 and 0.0004, OBJ 0.18 and 0.023, whose
    # metal spheres throw caustics on the floor; glTF turned 90 degrees 0.09
    # and 0.0005). The facing reference above: 0.032 and 0.0004.
    set(_prism_backdrop_out "${CMAKE_BINARY_DIR}/backdrop")
    set(_prism_backdrop_fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/backdrop")
    set(_prism_backdrop_env ${_prism_test_environment} PRISM_DISABLE_VULKAN=1)
    foreach(_case IN ITEMS "usd;tests/hydra/fixtures/backdrop.usda;dark;z;0.05;0.002"
                           "gltf;tests/gltf/features.gltf;light;y;0.15;0.002"
                           "obj;tests/obj/pbr.obj;dark;y;0.35;0.05"
                           "gltf_azimuth;tests/gltf/features.gltf;light;y;0.18;0.002;90")
        list(GET _case 0 _name)
        list(GET _case 1 _scene)
        list(GET _case 2 _style)
        list(GET _case 3 _axis)
        list(GET _case 4 _tolerance)
        list(GET _case 5 _meanTolerance)
        set(_azimuth)
        set(_note "Backdrop: ${_style}, up axis ${_axis}")
        list(LENGTH _case _fields)
        if(_fields GREATER 6)
            list(GET _case 6 _degrees)
            set(_azimuth --backdrop-azimuth ${_degrees})
            set(_note "${_note}, azimuth ${_degrees}")
        endif()
        add_test(NAME prism_backdrop_${_name}_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/${_scene}" --backdrop ${_style} ${_azimuth}
                --width 72 --height 48 --spp 32 --seed 3 ${_prism_fixed_sampling} --device cpu
                --output "${_prism_backdrop_out}/${_name}.exr")
        set_tests_properties(prism_backdrop_${_name}_render PROPERTIES ENVIRONMENT "${_prism_backdrop_env}"
            FIXTURES_SETUP prism_backdrop_${_name}
            PASS_REGULAR_EXPRESSION "${_note}")
        add_test(NAME prism_backdrop_${_name}_reference
            COMMAND prism_compare_images "${_prism_backdrop_fixtures}/${_name}.exr"
                "${_prism_backdrop_out}/${_name}.exr" --tolerance ${_tolerance} --mean-tolerance ${_meanTolerance})
        set_tests_properties(prism_backdrop_${_name}_reference PROPERTIES FIXTURES_REQUIRED prism_backdrop_${_name})
    endforeach()
    # The environment's default (PRISM_BACKDROP), below the option; an
    # unknown style and --material are errors.
    # Each test writes its own image: tests may run at the same time.
    set(_prism_backdrop_quick --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/obj/pbr.obj" --width 8 --height 8
        --spp 1 ${_prism_fixed_sampling} --device cpu)
    add_test(NAME prism_backdrop_environment COMMAND PrismRT ${_prism_backdrop_quick} --output "${_prism_backdrop_out}/environment.exr")
    set_tests_properties(prism_backdrop_environment PROPERTIES
        ENVIRONMENT "${_prism_backdrop_env};PRISM_BACKDROP=light" PASS_REGULAR_EXPRESSION "Backdrop: light, up axis y")
    add_test(NAME prism_backdrop_option_over_environment
        COMMAND PrismRT ${_prism_backdrop_quick} --output "${_prism_backdrop_out}/option_over_environment.exr" --backdrop none --camera-position 2,2,4 --camera-target 0,0,0)
    set_tests_properties(prism_backdrop_option_over_environment PROPERTIES
        ENVIRONMENT "${_prism_backdrop_env};PRISM_BACKDROP=light" FAIL_REGULAR_EXPRESSION "Backdrop:")
    add_test(NAME prism_backdrop_unknown_style COMMAND PrismRT ${_prism_backdrop_quick} --output "${_prism_backdrop_out}/unknown_style.exr" --backdrop grey)
    set_tests_properties(prism_backdrop_unknown_style PROPERTIES ENVIRONMENT "${_prism_backdrop_env}"
        PASS_REGULAR_EXPRESSION "--backdrop takes none, light or dark")
    add_test(NAME prism_backdrop_unknown_shape COMMAND PrismRT ${_prism_backdrop_quick} --output "${_prism_backdrop_out}/unknown_shape.exr" --backdrop light
        --backdrop-shape curved)
    set_tests_properties(prism_backdrop_unknown_shape PROPERTIES ENVIRONMENT "${_prism_backdrop_env}"
        PASS_REGULAR_EXPRESSION "--backdrop-shape takes cyclorama or wall")
    # The wall renders from the CLI; its note names the shape (the cyclorama's does not).
    add_test(NAME prism_backdrop_wall_render
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/gltf/features.gltf" --backdrop light
            --backdrop-shape wall --width 72 --height 48 --spp 32 --seed 3 ${_prism_fixed_sampling} --device cpu
            --output "${_prism_backdrop_out}/wall.exr")
    set_tests_properties(prism_backdrop_wall_render PROPERTIES ENVIRONMENT "${_prism_backdrop_env}"
        PASS_REGULAR_EXPRESSION "Backdrop: light, wall, up axis y")
    add_test(NAME prism_backdrop_material_conflict
        COMMAND PrismRT --material "${_prism_preview_fixtures}/two_materials.mtlx" --backdrop light
            --width 8 --height 8 --spp 1 --device cpu --output "${_prism_backdrop_out}/material_conflict.exr")
    set_tests_properties(prism_backdrop_material_conflict PROPERTIES ENVIRONMENT "${_prism_backdrop_env}"
        PASS_REGULAR_EXPRESSION "--backdrop does not apply to --material")
    add_test(NAME prism_mtlx_texture_paths
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> -DCOMPARE=$<TARGET_FILE:prism_compare_images>
            "-DTEXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/obj/checker.png"
            "-DOUTPUT=${CMAKE_BINARY_DIR}/mtlx_texture_paths"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/materials/mtlx_texture_paths.cmake")
    set_tests_properties(prism_mtlx_texture_paths PROPERTIES ENVIRONMENT "${_prism_preview_env}")
    # Render settings: material binding purposes and prism:* settings of the
    # chosen settings prim, and RenderProducts with their RenderVars.
    foreach(_settings Preview AllPurpose)
        string(TOLOWER "${_settings}" _name)
        prism_add_parity_fixture(NAME binding_${_name} SCENE tests/hydra/fixtures/render_settings_binding.usda
            WIDTH 32 HEIGHT 32 SPP 4 ARGS --render-settings /Render/${_settings})
    endforeach()
    prism_add_parity_fixture(NAME render_products SCENE tests/hydra/fixtures/render_products.usda
        PRODUCTS render_products_beauty.exr render_products_beauty.png render_products_side.exr
        EXACT_LAYERS render_products_beauty.exr:Normal render_products_side.exr:Neye)
    # OpenImageIO attributes of a product (prism:output:oiioAttributes): both
    # front ends write the same images and the settings reach the files.
    prism_add_parity_fixture(NAME output_attributes SCENE tests/hydra/fixtures/product_attributes.usda
        PRODUCTS product_attributes.png product_attributes.jpg product_attributes_parts.exr)
    add_test(NAME prism_output_attributes_files
        COMMAND prism_render_settings_test --check-attributes "${CMAKE_BINARY_DIR}/parity/output_attributes")
    set_tests_properties(prism_output_attributes_files PROPERTIES FIXTURES_REQUIRED prism_parity_output_attributes
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
    # --output-oiio-attrib replaces a product's attribute of the same name.
    add_test(NAME prism_output_attributes_flag_cli
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/product_attributes.usda"
            --device cpu --output-dir "${CMAKE_BINARY_DIR}/output_attributes_flag/cli" ${_prism_fixed_sampling} --seed 0
            --output-oiio-attrib jpeg:subsampling=4:2:0)
    add_test(NAME prism_output_attributes_flag_files
        COMMAND prism_render_settings_test --check-attributes-cli "${CMAKE_BINARY_DIR}/output_attributes_flag")
    set_tests_properties(prism_output_attributes_flag_cli PROPERTIES FIXTURES_SETUP prism_output_attributes_flag
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
    set_tests_properties(prism_output_attributes_flag_files PROPERTIES FIXTURES_REQUIRED prism_output_attributes_flag
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
    prism_add_parity_fixture(NAME render_crop SCENE tests/hydra/fixtures/render_settings_crop.usda
        PRODUCTS crop_full.exr crop_window.exr crop_wide.exr ARGS --spp 16
        EXACT_LAYERS crop_window.exr:Normal)
    # UsdLux and geometry features (docs/site/usd_support.md): both
    # loaders render the fixture, prism_scene_features_test checks each render.
    # <feature>:<fixture>
    set(_prism_scene_features
        camera_visibility:light_camera_visibility
        dome_temperature:dome_color_temperature
        invisible_ids:pointinstancer_invisible_ids
        display_color:display_color_interpolation
        display_color_reader:display_color_reader
        glass_furnace:glass_furnace
        textured_emitter:textured_emitter)
    foreach(_entry IN LISTS _prism_scene_features)
        string(REPLACE ":" ";" _parts "${_entry}")
        list(GET _parts 0 _feature)
        list(GET _parts 1 _scene)
        set(_dome)
        if(_scene STREQUAL "textured_emitter")
            set(_dome NO_DOME)
        endif()
        prism_add_parity_fixture(NAME ${_scene} SCENE tests/hydra/fixtures/${_scene}.usda ${_dome})
        if(TARGET prism_scene_features_test)
            foreach(_frontend cli hydra)
                add_test(NAME prism_scene_features_${_feature}_${_frontend}
                    COMMAND prism_scene_features_test ${_feature}
                        "${prism_parity_${_scene}_dir}/${_frontend}/image.exr")
                set_tests_properties(prism_scene_features_${_feature}_${_frontend} PROPERTIES
                    FIXTURES_REQUIRED prism_parity_${_scene})
            endforeach()
        endif()
    endforeach()
    # prism:geometry:honorDoubleSided (the fixture's render settings turn it on),
    # with a mirrored (negative scale) card.
    prism_add_parity_fixture(NAME double_sided SCENE tests/hydra/fixtures/double_sided.usda
        ARGS --render-settings /Render/Settings)
    if(TARGET prism_scene_features_test)
        foreach(_frontend cli hydra)
            add_test(NAME prism_scene_features_double_sided_${_frontend}
                COMMAND prism_scene_features_test double_sided "${prism_parity_double_sided_dir}/${_frontend}/image.exr")
            set_tests_properties(prism_scene_features_double_sided_${_frontend} PROPERTIES
                FIXTURES_REQUIRED prism_parity_double_sided)
        endforeach()
    endif()
    # Dome camera visibility from the render settings (prism:domeLightCameraVisibility,
    # Hydra's domeLightCameraVisibility): both loaders light the sphere with a dome the
    # camera does not see; the CLI's --dome-camera-visibility takes precedence over it.
    prism_add_parity_fixture(NAME dome_camera_visibility SCENE tests/hydra/fixtures/dome_camera_visibility.usda
        PRODUCTS dome_camera_visibility.exr)
    if(TARGET prism_scene_features_test)
        foreach(_frontend cli hydra)
            add_test(NAME prism_scene_features_dome_hidden_${_frontend}
                COMMAND prism_scene_features_test dome_hidden
                    "${prism_parity_dome_camera_visibility_dir}/${_frontend}/dome_camera_visibility.exr")
            set_tests_properties(prism_scene_features_dome_hidden_${_frontend} PROPERTIES
                FIXTURES_REQUIRED prism_parity_dome_camera_visibility)
        endforeach()
        add_test(NAME prism_dome_camera_visibility_flag_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/dome_camera_visibility.usda"
                --dome-camera-visibility true --device cpu
                ${_prism_fixed_sampling} --seed 0 --output-dir "${prism_parity_dome_camera_visibility_dir}/flag")
        set_tests_properties(prism_dome_camera_visibility_flag_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
            FIXTURES_REQUIRED prism_parity_dome_camera_visibility FIXTURES_SETUP prism_dome_camera_visibility_flag)
        add_test(NAME prism_scene_features_dome_visible_cli
            COMMAND prism_scene_features_test dome_visible
                "${prism_parity_dome_camera_visibility_dir}/flag/dome_camera_visibility.exr")
        set_tests_properties(prism_scene_features_dome_visible_cli PROPERTIES
            FIXTURES_REQUIRED prism_dome_camera_visibility_flag)
    endif()
    # The same and point instances of a mesh whose faces cull differently
    # (mirrored, turned, stretched), on Vulkan with the back faces culled by
    # the traversal hardware (PRISM_VULKAN_HARDWARE_CULLING) and without,
    # against the Hydra delegate on the CPU.
    if(PRISM_ENABLE_VULKAN)
        prism_add_parity_fixture(NAME double_sided_hardware_culling_vulkan
            SCENE tests/hydra/fixtures/double_sided.usda CLI_DEVICE vulkan
            ARGS --render-settings /Render/Settings ENV PRISM_VULKAN_HARDWARE_CULLING=1)
        if(TARGET prism_scene_features_test)
            add_test(NAME prism_scene_features_double_sided_hardware_culling_vulkan
                COMMAND prism_scene_features_test double_sided
                    "${prism_parity_double_sided_hardware_culling_vulkan_dir}/cli/image.exr")
            set_tests_properties(prism_scene_features_double_sided_hardware_culling_vulkan PROPERTIES
                FIXTURES_REQUIRED prism_parity_double_sided_hardware_culling_vulkan)
        endif()
        foreach(_hardware 0 1)
            prism_add_parity_fixture(NAME mirrored_placements_hardware${_hardware}_vulkan
                SCENE tests/hydra/fixtures/mirrored_placements.usda CLI_DEVICE vulkan NO_DOME
                WIDTH 96 HEIGHT 64 SPP 64 TOLERANCE 0.2 MEAN_TOLERANCE 0.03
                ARGS --render-settings /Render/Settings ENV PRISM_VULKAN_HARDWARE_CULLING=${_hardware})
        endforeach()
        # The hardware variant takes the default: culling by the hardware, except on a CPU
        # implementation of Vulkan, which culls in the shader (HardwareCullingSetting).
        foreach(_variant culling_instances culling_instances_hardware)
            set(_env PRISM_VULKAN_HARDWARE_CULLING=0)
            if(_variant STREQUAL "culling_instances_hardware")
                set(_env "")
            endif()
            prism_add_parity_fixture(NAME ${_variant}_vulkan SCENE tests/hydra/fixtures/culling_instances.usda
                CLI_DEVICE vulkan WIDTH 96 HEIGHT 48 SPP 64 TOLERANCE 0.1 MEAN_TOLERANCE 0.02
                ARGS --render-settings /Render/Settings ENV ${_env})
        endforeach()
        # Culling by the hardware (the default) and in the shader: the same image.
        if(TARGET prism_compare_images)
            add_test(NAME prism_culling_instances_hardware_exact_vulkan
                COMMAND prism_compare_images "${prism_parity_culling_instances_vulkan_dir}/cli/image.exr"
                    "${prism_parity_culling_instances_hardware_vulkan_dir}/cli/image.exr" --exact)
            set_tests_properties(prism_culling_instances_hardware_exact_vulkan PROPERTIES
                FIXTURES_REQUIRED "prism_parity_culling_instances_vulkan;prism_parity_culling_instances_hardware_vulkan")
        endif()
    endif()
    # UsdLuxDomeLight's lat-long orientation (the OpenEXR convention), seen
    # from two cameras by both loaders and by the CLI's --env, which replaces
    # the dome with the same image.
    foreach(_camera NegZ PosZ)
        prism_add_parity_fixture(NAME dome_orientation_${_camera} SCENE tests/hydra/fixtures/dome_orientation.usda
            CAMERA /World/Camera${_camera} SPP 32 ARGS --working-space lin_rec709
            CLI_ARGS --max-sample-radiance 0 --max-indirect-radiance 0 HYDRA_ARGS --sample-clamp 0 --indirect-clamp 0)
        add_test(NAME prism_dome_orientation_env_${_camera}
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/dome_orientation.usda"
                --camera /World/Camera${_camera} --width 64 --height 64 --spp 32 --device cpu ${_prism_fixed_sampling}
                --working-space lin_rec709 --max-sample-radiance 0 --max-indirect-radiance 0 --env "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/dome_orientation.hdr"
                --output "${prism_parity_dome_orientation_${_camera}_dir}/env/image.exr")
        set_tests_properties(prism_dome_orientation_env_${_camera} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu" FIXTURES_SETUP prism_dome_orientation_env)
    endforeach()
    if(TARGET prism_scene_features_test)
        foreach(_frontend cli hydra env)
            set(_fixtures prism_parity_dome_orientation_NegZ prism_parity_dome_orientation_PosZ)
            if(_frontend STREQUAL "env")
                set(_fixtures prism_dome_orientation_env)
            endif()
            add_test(NAME prism_scene_features_dome_orientation_${_frontend}
                COMMAND prism_scene_features_test dome_orientation
                    "${prism_parity_dome_orientation_NegZ_dir}/${_frontend}/image.exr"
                    "${prism_parity_dome_orientation_PosZ_dir}/${_frontend}/image.exr")
            set_tests_properties(prism_scene_features_dome_orientation_${_frontend} PROPERTIES
                FIXTURES_REQUIRED "${_fixtures}")
        endforeach()
        # The dome's importance sampling agrees with its lookups: next-event
        # estimation of the sun and BSDF sampling alone light the ball alike.
        foreach(_sampling mis bsdf)
            add_test(NAME prism_scene_features_dome_orientation_${_sampling}_render
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/dome_orientation.usda"
                    --camera /World/CameraNegZ --width 32 --height 32 --spp 16384 ${_prism_fixed_sampling} --device cpu
                    --max-sample-radiance 0 --max-indirect-radiance 0 --environment-sampling ${_sampling}
                    --output "${CMAKE_BINARY_DIR}/scene_features/dome_orientation_${_sampling}.exr")
            set_tests_properties(prism_scene_features_dome_orientation_${_sampling}_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                FIXTURES_SETUP prism_scene_features_dome_orientation_sampling)
        endforeach()
        add_test(NAME prism_scene_features_dome_orientation_sampling
            COMMAND prism_scene_features_test dome_orientation_consistency
                "${CMAKE_BINARY_DIR}/scene_features/dome_orientation_mis.exr"
                "${CMAKE_BINARY_DIR}/scene_features/dome_orientation_bsdf.exr")
        set_tests_properties(prism_scene_features_dome_orientation_sampling PROPERTIES
            FIXTURES_REQUIRED prism_scene_features_dome_orientation_sampling)
        # A rough metal under a leaning material normal: next-event estimation
        # and BSDF sampling weigh the same BSDF.
        foreach(_sampling mis bsdf)
            add_test(NAME prism_scene_features_tilted_normal_${_sampling}_render
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/tilted_normal_metal.usda"
                    --camera /World/Camera --width 32 --height 32 --spp 1024 ${_prism_fixed_sampling} --device cpu
                    --max-sample-radiance 0 --max-indirect-radiance 0 --environment-sampling ${_sampling}
                    --output "${CMAKE_BINARY_DIR}/scene_features/tilted_normal_${_sampling}.exr")
            set_tests_properties(prism_scene_features_tilted_normal_${_sampling}_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                FIXTURES_SETUP prism_scene_features_tilted_normal_sampling)
        endforeach()
        add_test(NAME prism_scene_features_tilted_normal_sampling
            COMMAND prism_scene_features_test tilted_normal_consistency
                "${CMAKE_BINARY_DIR}/scene_features/tilted_normal_mis.exr"
                "${CMAKE_BINARY_DIR}/scene_features/tilted_normal_bsdf.exr")
        set_tests_properties(prism_scene_features_tilted_normal_sampling PROPERTIES
            FIXTURES_REQUIRED prism_scene_features_tilted_normal_sampling)
        # The dome's importance sampling covers the bilinear spread of a
        # one-texel sun: a diffuse ground's noise stays low (two seeds).
        set(_devices cpu)
        if(PRISM_ENABLE_VULKAN)
            list(APPEND _devices vulkan)
        endif()
        foreach(_device IN LISTS _devices)
            foreach(_seed 1 2)
                add_test(NAME prism_scene_features_dome_sun_noise_render_${_seed}_${_device}
                    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/dome_sun.usda"
                        --camera /World/Camera --width 32 --height 32 --spp 16 --seed ${_seed} ${_prism_fixed_sampling}
                        --device ${_device} --max-sample-radiance 0 --max-indirect-radiance 0
                        --output "${CMAKE_BINARY_DIR}/scene_features/dome_sun_${_device}_${_seed}.exr")
                set_tests_properties(prism_scene_features_dome_sun_noise_render_${_seed}_${_device} PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${_device}"
                    FIXTURES_SETUP prism_scene_features_dome_sun_noise_${_device})
            endforeach()
            add_test(NAME prism_scene_features_dome_sun_noise_${_device}
                COMMAND prism_scene_features_test dome_sun_noise
                    "${CMAKE_BINARY_DIR}/scene_features/dome_sun_${_device}_1.exr"
                    "${CMAKE_BINARY_DIR}/scene_features/dome_sun_${_device}_2.exr")
            set_tests_properties(prism_scene_features_dome_sun_noise_${_device} PROPERTIES
                FIXTURES_REQUIRED prism_scene_features_dome_sun_noise_${_device})
        endforeach()
        # Next-event estimation over both lights of a small table keeps the
        # camera's sample points stratified for each light: a checkered ground
        # lit by two sphere lights is less noisy than with one light chosen
        # (two seeds each), and both converge to the same picture.
        foreach(_device IN LISTS _devices)
            set(_two_lights_images)
            foreach(_mode all spatial)
                foreach(_seed 1 2)
                    set(_out "${CMAKE_BINARY_DIR}/scene_features/two_lights_${_device}_${_mode}_${_seed}.exr")
                    add_test(NAME prism_scene_features_two_lights_render_${_mode}_${_seed}_${_device}
                        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/two_lights.usda"
                            --camera /World/Camera --width 32 --height 32 --spp 256 --seed ${_seed}
                            ${_prism_fixed_sampling} --device ${_device} --max-sample-radiance 0 --max-indirect-radiance 0
                            --light-selection ${_mode} --output "${_out}")
                    set_tests_properties(prism_scene_features_two_lights_render_${_mode}_${_seed}_${_device} PROPERTIES
                        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${_device}"
                        FIXTURES_SETUP prism_scene_features_two_lights_noise_${_device})
                    list(APPEND _two_lights_images "${_out}")
                endforeach()
            endforeach()
            add_test(NAME prism_scene_features_two_lights_noise_${_device}
                COMMAND prism_scene_features_test two_lights_noise ${_two_lights_images})
            set_tests_properties(prism_scene_features_two_lights_noise_${_device} PROPERTIES
                FIXTURES_REQUIRED prism_scene_features_two_lights_noise_${_device})
        endforeach()
        foreach(_mode all spatial)
            add_test(NAME prism_scene_features_two_lights_converged_${_mode}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/two_lights.usda"
                    --camera /World/Camera --width 32 --height 32 --spp 2048 --seed 3
                    ${_prism_fixed_sampling} --device cpu --max-sample-radiance 0 --max-indirect-radiance 0
                    --light-selection ${_mode}
                    --output "${CMAKE_BINARY_DIR}/scene_features/two_lights_converged_${_mode}.exr")
            set_tests_properties(prism_scene_features_two_lights_converged_${_mode} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                FIXTURES_SETUP prism_scene_features_two_lights_consistency)
        endforeach()
        add_test(NAME prism_scene_features_two_lights_consistency
            COMMAND prism_scene_features_test two_lights_consistency
                "${CMAKE_BINARY_DIR}/scene_features/two_lights_converged_all.exr"
                "${CMAKE_BINARY_DIR}/scene_features/two_lights_converged_spatial.exr")
        set_tests_properties(prism_scene_features_two_lights_consistency PROPERTIES
            FIXTURES_REQUIRED prism_scene_features_two_lights_consistency)
        # Emissive analytic spheres sampled as lights (emissive_spheres.usda,
        # --emissive-sphere-nee): far less noisy than BSDF hits alone (two seeds
        # each), and both converge to the same picture.
        foreach(_device IN LISTS _devices)
            set(_sphere_images)
            foreach(_mode true false)
                foreach(_seed 1 2)
                    set(_out "${CMAKE_BINARY_DIR}/scene_features/emissive_spheres_${_device}_${_mode}_${_seed}.exr")
                    add_test(NAME prism_scene_features_emissive_spheres_render_${_mode}_${_seed}_${_device}
                        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/emissive_spheres.usda"
                            --camera /World/Camera --width 32 --height 32 --spp 64 --seed ${_seed}
                            ${_prism_fixed_sampling} --device ${_device} --max-sample-radiance 0 --max-indirect-radiance 0
                            --emissive-sphere-nee ${_mode} --output "${_out}")
                    set_tests_properties(prism_scene_features_emissive_spheres_render_${_mode}_${_seed}_${_device} PROPERTIES
                        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${_device}"
                        FIXTURES_SETUP prism_scene_features_emissive_spheres_noise_${_device})
                    list(APPEND _sphere_images "${_out}")
                endforeach()
            endforeach()
            add_test(NAME prism_scene_features_emissive_spheres_noise_${_device}
                COMMAND prism_scene_features_test emissive_spheres_noise ${_sphere_images})
            set_tests_properties(prism_scene_features_emissive_spheres_noise_${_device} PROPERTIES
                FIXTURES_REQUIRED prism_scene_features_emissive_spheres_noise_${_device})
        endforeach()
        # The same spheres under a reflection: still sampled as lights (CPU).
        set(_mirrored_images)
        foreach(_mode true false)
            foreach(_seed 1 2)
                set(_out "${CMAKE_BINARY_DIR}/scene_features/emissive_spheres_mirrored_${_mode}_${_seed}.exr")
                add_test(NAME prism_scene_features_emissive_spheres_mirrored_render_${_mode}_${_seed}
                    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/emissive_spheres_mirrored.usda"
                        --camera /Mirror/Camera --width 32 --height 32 --spp 64 --seed ${_seed}
                        ${_prism_fixed_sampling} --device cpu --max-sample-radiance 0 --max-indirect-radiance 0
                        --emissive-sphere-nee ${_mode} --output "${_out}")
                set_tests_properties(prism_scene_features_emissive_spheres_mirrored_render_${_mode}_${_seed} PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                    FIXTURES_SETUP prism_scene_features_emissive_spheres_mirrored_noise)
                list(APPEND _mirrored_images "${_out}")
            endforeach()
        endforeach()
        add_test(NAME prism_scene_features_emissive_spheres_mirrored_noise
            COMMAND prism_scene_features_test emissive_spheres_noise ${_mirrored_images})
        set_tests_properties(prism_scene_features_emissive_spheres_mirrored_noise PROPERTIES
            FIXTURES_REQUIRED prism_scene_features_emissive_spheres_mirrored_noise)
        foreach(_mode true false)
            add_test(NAME prism_scene_features_emissive_spheres_converged_${_mode}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/emissive_spheres.usda"
                    --camera /World/Camera --width 32 --height 32 --spp 8192 --seed 3
                    ${_prism_fixed_sampling} --device cpu --max-sample-radiance 0 --max-indirect-radiance 0
                    --emissive-sphere-nee ${_mode}
                    --output "${CMAKE_BINARY_DIR}/scene_features/emissive_spheres_converged_${_mode}.exr")
            set_tests_properties(prism_scene_features_emissive_spheres_converged_${_mode} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                FIXTURES_SETUP prism_scene_features_emissive_spheres_consistency)
        endforeach()
        add_test(NAME prism_scene_features_emissive_spheres_consistency
            COMMAND prism_scene_features_test emissive_spheres_consistency
                "${CMAKE_BINARY_DIR}/scene_features/emissive_spheres_converged_true.exr"
                "${CMAKE_BINARY_DIR}/scene_features/emissive_spheres_converged_false.exr")
        set_tests_properties(prism_scene_features_emissive_spheres_consistency PROPERTIES
            FIXTURES_REQUIRED prism_scene_features_emissive_spheres_consistency)
        # The sampling settings converge to the picture without them (CPU,
        # two renders each, each setting explicit): the dome sampled besides
        # one other light (dome_and_light.usda with one light chosen per
        # vertex), and dome samples folded above reflection-only surfaces
        # (dome_sun.usda).
        foreach(_case "separate_dome|dome_and_light|--light-selection spatial|--separate-dome true|--separate-dome false|16384"
                      "dome_folding|dome_sun||--dome-folding true|--dome-folding false|4096")
            string(REPLACE "|" ";" _parts "${_case}")
            list(GET _parts 0 _name)
            list(GET _parts 1 _fixture)
            list(GET _parts 2 _common)
            list(GET _parts 3 _option)
            list(GET _parts 4 _option_off)
            list(GET _parts 5 _spp)
            separate_arguments(_common)
            separate_arguments(_option)
            separate_arguments(_option_off)
            foreach(_mode on off)
                set(_args ${_common})
                if(_mode STREQUAL "on")
                    list(APPEND _args ${_option})
                else()
                    list(APPEND _args ${_option_off})
                endif()
                add_test(NAME prism_scene_features_${_name}_converged_${_mode}
                    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_fixture}.usda"
                        --camera /World/Camera --width 32 --height 32 --spp ${_spp} --seed 3
                        ${_prism_fixed_sampling} --device cpu --max-sample-radiance 0 --max-indirect-radiance 0 ${_args}
                        --output "${CMAKE_BINARY_DIR}/scene_features/${_name}_converged_${_mode}.exr")
                set_tests_properties(prism_scene_features_${_name}_converged_${_mode} PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                    FIXTURES_SETUP prism_scene_features_${_name}_consistency)
            endforeach()
            add_test(NAME prism_scene_features_${_name}_consistency
                COMMAND prism_scene_features_test emissive_spheres_consistency
                    "${CMAKE_BINARY_DIR}/scene_features/${_name}_converged_on.exr"
                    "${CMAKE_BINARY_DIR}/scene_features/${_name}_converged_off.exr")
            set_tests_properties(prism_scene_features_${_name}_consistency PROPERTIES
                FIXTURES_REQUIRED prism_scene_features_${_name}_consistency)
        endforeach()
        # The same over a dome and one sphere light, the ball a mirror
        # (dome_and_light.usda): every light at the first hit and at what a
        # chain of sharp scatterings shows is less noisy than one light chosen
        # (two seeds each), and both converge to the same picture (at 16384
        # spp: one light chosen is still too noisy for the check at 2048).
        # Without the separate dome: with it, one light chosen beside the
        # dome samples both lights here, as every light does.
        foreach(_device IN LISTS _devices)
            set(_dome_light_images)
            foreach(_mode all spatial)
                foreach(_seed 1 2)
                    set(_out "${CMAKE_BINARY_DIR}/scene_features/dome_light_${_device}_${_mode}_${_seed}.exr")
                    add_test(NAME prism_scene_features_dome_light_render_${_mode}_${_seed}_${_device}
                        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/dome_and_light.usda"
                            --camera /World/Camera --width 32 --height 32 --spp 256 --seed ${_seed}
                            ${_prism_fixed_sampling} --device ${_device} --max-sample-radiance 0 --max-indirect-radiance 0
                            --light-selection ${_mode} --separate-dome false --output "${_out}")
                    set_tests_properties(prism_scene_features_dome_light_render_${_mode}_${_seed}_${_device} PROPERTIES
                        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${_device}"
                        FIXTURES_SETUP prism_scene_features_dome_light_noise_${_device})
                    list(APPEND _dome_light_images "${_out}")
                endforeach()
            endforeach()
            add_test(NAME prism_scene_features_dome_light_noise_${_device}
                COMMAND prism_scene_features_test two_lights_noise ${_dome_light_images})
            set_tests_properties(prism_scene_features_dome_light_noise_${_device} PROPERTIES
                FIXTURES_REQUIRED prism_scene_features_dome_light_noise_${_device})
        endforeach()
        foreach(_mode all spatial)
            add_test(NAME prism_scene_features_dome_light_converged_${_mode}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/dome_and_light.usda"
                    --camera /World/Camera --width 32 --height 32 --spp 16384 --seed 3
                    ${_prism_fixed_sampling} --device cpu --max-sample-radiance 0 --max-indirect-radiance 0
                    --light-selection ${_mode}
                    --output "${CMAKE_BINARY_DIR}/scene_features/dome_light_converged_${_mode}.exr")
            set_tests_properties(prism_scene_features_dome_light_converged_${_mode} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                FIXTURES_SETUP prism_scene_features_dome_light_consistency)
        endforeach()
        add_test(NAME prism_scene_features_dome_light_consistency
            COMMAND prism_scene_features_test two_lights_consistency
                "${CMAKE_BINARY_DIR}/scene_features/dome_light_converged_all.exr"
                "${CMAKE_BINARY_DIR}/scene_features/dome_light_converged_spatial.exr")
        set_tests_properties(prism_scene_features_dome_light_consistency PROPERTIES
            FIXTURES_REQUIRED prism_scene_features_dome_light_consistency)
        # Boundary probes: a scattering cube behind a sharp
        # interface lit by a small sphere light is less noisy with them than
        # without (two seeds each), and both converge to the same picture
        # (with every light at the walks' exits, and with one light chosen).
        foreach(_device IN LISTS _devices)
            set(_sss_probe_images)
            foreach(_mode true false)
                foreach(_seed 1 2)
                    set(_out "${CMAKE_BINARY_DIR}/scene_features/sss_glossy_cube_${_device}_${_mode}_${_seed}.exr")
                    add_test(NAME prism_scene_features_sss_probes_render_${_mode}_${_seed}_${_device}
                        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/sss_glossy_cube.usda"
                            --camera /World/Camera --width 32 --height 32 --spp 256 --seed ${_seed}
                            ${_prism_fixed_sampling} --device ${_device} --max-sample-radiance 0 --max-indirect-radiance 0
                            --medium-guiding ${_mode} --output "${_out}")
                    set_tests_properties(prism_scene_features_sss_probes_render_${_mode}_${_seed}_${_device} PROPERTIES
                        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${_device}"
                        FIXTURES_SETUP prism_scene_features_sss_probes_noise_${_device})
                    list(APPEND _sss_probe_images "${_out}")
                endforeach()
            endforeach()
            add_test(NAME prism_scene_features_sss_probes_noise_${_device}
                COMMAND prism_scene_features_test sss_probes_noise ${_sss_probe_images})
            set_tests_properties(prism_scene_features_sss_probes_noise_${_device} PROPERTIES
                FIXTURES_REQUIRED prism_scene_features_sss_probes_noise_${_device})
        endforeach()
        foreach(_mode probes walk)
            if(_mode STREQUAL "probes")
                set(_sss_args --medium-guiding true --light-selection all)
            else()
                set(_sss_args --medium-guiding false --light-selection spatial)
            endif()
            add_test(NAME prism_scene_features_sss_probes_converged_${_mode}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/sss_glossy_cube.usda"
                    --camera /World/Camera --width 32 --height 32 --spp 4096 --seed 3
                    ${_prism_fixed_sampling} --device cpu --max-sample-radiance 0 --max-indirect-radiance 0 ${_sss_args}
                    --output "${CMAKE_BINARY_DIR}/scene_features/sss_glossy_cube_converged_${_mode}.exr")
            set_tests_properties(prism_scene_features_sss_probes_converged_${_mode} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                FIXTURES_SETUP prism_scene_features_sss_probes_consistency)
        endforeach()
        add_test(NAME prism_scene_features_sss_probes_consistency
            COMMAND prism_scene_features_test sss_probes_consistency
                "${CMAKE_BINARY_DIR}/scene_features/sss_glossy_cube_converged_probes.exr"
                "${CMAKE_BINARY_DIR}/scene_features/sss_glossy_cube_converged_walk.exr")
        set_tests_properties(prism_scene_features_sss_probes_consistency PROPERTIES
            FIXTURES_REQUIRED prism_scene_features_sss_probes_consistency)
        # Light samples from the scattering events of a fog behind an
        # index-matched boundary (matched_boundary_fog.usda, --medium-guiding):
        # far less noisy than the walk alone (two seeds each), and both converge
        # to the same picture. CPU: the integrator is shared with the GPU devices.
        set(_matched_fog "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/matched_boundary_fog.usda")
        set(_matched_fog_images)
        foreach(_mode true false)
            foreach(_seed 1 2)
                set(_out "${CMAKE_BINARY_DIR}/scene_features/matched_fog_${_mode}_${_seed}.exr")
                add_test(NAME prism_scene_features_matched_fog_render_${_mode}_${_seed}
                    COMMAND PrismRT --scene "${_matched_fog}" --camera /World/Camera --width 32 --height 32
                        --spp 256 --seed ${_seed} ${_prism_fixed_sampling} --device cpu --denoise none
                        --default-dome false --max-sample-radiance 0 --max-indirect-radiance 0
                        --medium-guiding ${_mode} --output "${_out}")
                set_tests_properties(prism_scene_features_matched_fog_render_${_mode}_${_seed} PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                    FIXTURES_SETUP prism_scene_features_matched_fog_noise)
                list(APPEND _matched_fog_images "${_out}")
            endforeach()
        endforeach()
        add_test(NAME prism_scene_features_matched_fog_noise
            COMMAND prism_scene_features_test matched_fog_noise ${_matched_fog_images})
        set_tests_properties(prism_scene_features_matched_fog_noise PROPERTIES
            FIXTURES_REQUIRED prism_scene_features_matched_fog_noise)
        # Converged at 16x16, where the walk alone (four times the samples)
        # settles within half the tolerances: measured within 0.53% in the mean
        # and 0.023 in the worst block between seeds.
        foreach(_mode true false)
            if(_mode)
                set(_spp 16384)
            else()
                set(_spp 65536)
            endif()
            add_test(NAME prism_scene_features_matched_fog_converged_${_mode}
                COMMAND PrismRT --scene "${_matched_fog}" --camera /World/Camera --width 16 --height 16
                    --spp ${_spp} --seed 3 ${_prism_fixed_sampling} --device cpu --denoise none --default-dome false
                    --max-sample-radiance 0 --max-indirect-radiance 0 --medium-guiding ${_mode}
                    --output "${CMAKE_BINARY_DIR}/scene_features/matched_fog_converged_${_mode}.exr")
            set_tests_properties(prism_scene_features_matched_fog_converged_${_mode} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                FIXTURES_SETUP prism_scene_features_matched_fog_consistency)
        endforeach()
        add_test(NAME prism_scene_features_matched_fog_consistency
            COMMAND prism_scene_features_test matched_fog_consistency
                "${CMAKE_BINARY_DIR}/scene_features/matched_fog_converged_true.exr"
                "${CMAKE_BINARY_DIR}/scene_features/matched_fog_converged_false.exr")
        set_tests_properties(prism_scene_features_matched_fog_consistency PROPERTIES
            FIXTURES_REQUIRED prism_scene_features_matched_fog_consistency)
        # The same fixture on Vulkan against the CPU, both with the walk alone
        # (the GPU's default estimator). With one seed the two devices draw the
        # same samples: measured 1e-4 to 4e-3 normalized RMSE, mean luminance
        # within 6e-5 (two CPU seeds: 0.21, 0.6%). With the cube's bottom face
        # on the ground plane the devices broke the tie differently: 0.09, 2.8%.
        if(PRISM_ENABLE_VULKAN AND TARGET prism_compare_images)
            foreach(_device cpu vulkan)
                add_test(NAME prism_scene_features_sss_parity_render_${_device}
                    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/sss_glossy_cube.usda"
                        --camera /World/Camera --width 32 --height 32 --spp 1024 --seed 1
                        ${_prism_fixed_sampling} --device ${_device} --max-sample-radiance 0 --max-indirect-radiance 0
                        --medium-guiding false --light-selection spatial
                        --output "${CMAKE_BINARY_DIR}/scene_features/sss_glossy_cube_parity_${_device}.exr")
                set_tests_properties(prism_scene_features_sss_parity_render_${_device} PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${_device}"
                    FIXTURES_SETUP prism_scene_features_sss_parity_vulkan
                    FAIL_REGULAR_EXPRESSION "cannot render the scene on the GPU")
            endforeach()
            add_test(NAME prism_scene_features_sss_parity_vulkan
                COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/scene_features/sss_glossy_cube_parity_cpu.exr"
                    "${CMAKE_BINARY_DIR}/scene_features/sss_glossy_cube_parity_vulkan.exr"
                    --tolerance 0.05 --mean-tolerance 0.01)
            set_tests_properties(prism_scene_features_sss_parity_vulkan PROPERTIES
                FIXTURES_REQUIRED prism_scene_features_sss_parity_vulkan)
        endif()
    endif()
    # triplanarprojection with colour-space-tagged files compiles in both
    # loaders (MaterialX 1.39.5's generator crashed on it).
    prism_add_parity_fixture(NAME triplanar_colorspace SCENE tests/hydra/fixtures/triplanar_colorspace.usda)
    set_tests_properties(prism_parity_triplanar_colorspace_cli prism_parity_triplanar_colorspace_hydra
        PROPERTIES FAIL_REGULAR_EXPRESSION "magenta error material;MDL generation failed")
    # The same scene on Vulkan against the CPU. The default hardware sampler
    # filters differently from OpenImageIO at sharp texture edges, which the
    # object-space projection makes crisp; the reference filter is the CPU's
    # filter in software, so the lookups agree and the tolerance stays tight.
    if(PRISM_ENABLE_VULKAN)
        prism_add_parity_fixture(NAME triplanar_colorspace_vulkan SCENE tests/hydra/fixtures/triplanar_colorspace.usda
            WIDTH 128 HEIGHT 96 SPP 64 CLI_DEVICE vulkan CLI_ARGS --gpu-texture-filter reference
            TOLERANCE 0.0005 MEAN_TOLERANCE 0.0001)
        set_tests_properties(prism_parity_triplanar_colorspace_vulkan_cli PROPERTIES
            FAIL_REGULAR_EXPRESSION "magenta error material;MDL generation failed;cannot render the scene on the GPU")
    endif()
    # Networks whose MaterialX documents do not match MaterialX's definitions
    # (DocumentLoader's declaration repairs) compile in both loaders.
    prism_add_parity_fixture(NAME declaration_repairs SCENE tests/hydra/fixtures/declaration_repairs.usda)
    set_tests_properties(prism_parity_declaration_repairs_cli prism_parity_declaration_repairs_hydra
        PROPERTIES FAIL_REGULAR_EXPRESSION "magenta error material;MDL generation failed")
    # UsdLuxRectLight's texture orientation, on a camera-visible light.
    prism_add_parity_fixture(NAME rect_light_texture SCENE tests/hydra/fixtures/rect_light_texture.usda
        ARGS --working-space lin_rec709)
    if(TARGET prism_scene_features_test)
        foreach(_frontend cli hydra)
            add_test(NAME prism_scene_features_rect_light_texture_${_frontend}
                COMMAND prism_scene_features_test rect_light_texture
                    "${prism_parity_rect_light_texture_dir}/${_frontend}/image.exr")
            set_tests_properties(prism_scene_features_rect_light_texture_${_frontend} PROPERTIES
                FIXTURES_REQUIRED prism_parity_rect_light_texture)
        endforeach()
    endif()
    if(PRISM_ENABLE_VULKAN AND TARGET prism_scene_features_test)
        # The GPU device shares rectTexcoord (shaders/integrator/light_sampling.h)
        # and samples the texture as the CPU does (bilinear, clamped to the edge
        # texels): the two images match, quadrant edges included.
        add_test(NAME prism_scene_features_rect_light_texture_render_vulkan
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/rect_light_texture.usda"
                --camera /World/Camera --width 64 --height 64 --spp 16 --device vulkan ${_prism_fixed_sampling}
                --working-space lin_rec709 --output "${prism_parity_rect_light_texture_dir}/vulkan/image.exr")
        set_tests_properties(prism_scene_features_rect_light_texture_render_vulkan PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=vulkan" FIXTURES_SETUP prism_rect_light_texture_vulkan)
        add_test(NAME prism_scene_features_rect_light_texture_vulkan
            COMMAND prism_scene_features_test rect_light_texture
                "${prism_parity_rect_light_texture_dir}/vulkan/image.exr")
        set_tests_properties(prism_scene_features_rect_light_texture_vulkan PROPERTIES
            FIXTURES_REQUIRED prism_rect_light_texture_vulkan)
        add_test(NAME prism_scene_features_rect_light_texture_vulkan_match
            COMMAND prism_compare_images "${prism_parity_rect_light_texture_dir}/cli/image.exr"
                "${prism_parity_rect_light_texture_dir}/vulkan/image.exr" --tolerance 0.01)
        set_tests_properties(prism_scene_features_rect_light_texture_vulkan_match PROPERTIES
            FIXTURES_REQUIRED "prism_parity_rect_light_texture;prism_rect_light_texture_vulkan")
    endif()
    if(PRISM_ENABLE_VULKAN)
        # The GPU device's lookups and sampling (gpu_environment.hlsl) against the
        # CPU's.
        prism_add_parity_fixture(NAME dome_orientation_vulkan SCENE tests/hydra/fixtures/dome_orientation.usda
            CAMERA /World/CameraNegZ SPP 32 ARGS --working-space lin_rec709
            CLI_ARGS --max-sample-radiance 0 --max-indirect-radiance 0 HYDRA_ARGS --sample-clamp 0 --indirect-clamp 0 CLI_DEVICE vulkan)
        # The same dome map inside a usdz package, on the GPU device.
        prism_add_parity_fixture(NAME dome_usdz_vulkan SCENE tests/hydra/fixtures/dome_assets/scene_usdz.usda
            WIDTH 96 HEIGHT 96 SPP 32 ARGS --working-space lin_rec709
            CLI_ARGS --max-sample-radiance 0 --max-indirect-radiance 0 HYDRA_ARGS --sample-clamp 0 --indirect-clamp 0 CLI_DEVICE vulkan)
    endif()
    # The level a dome is looked up at, near the horizon and towards the pole.
    foreach(_device vulkan metal)
        string(TOUPPER "${_device}" _upper)
        if(PRISM_ENABLE_${_upper})
            foreach(_camera Horizon Up)
                prism_add_parity_fixture(NAME dome_noise_${_camera}_${_device} SCENE tests/hydra/fixtures/dome_noise.usda
                    CAMERA /World/${_camera} WIDTH 16 HEIGHT 16 CLI_DEVICE ${_device})
            endforeach()
        endif()
    endforeach()
    # prism:materials:sssFallback (and --sss-fallback) from the render settings, on both
    # loaders; the check shows the setting took effect.
    prism_add_parity_fixture(NAME sss_fallback SCENE tests/hydra/fixtures/sss_fallback.usda
        ARGS --render-settings /Render/Settings)
    if(TARGET prism_scene_features_test)
        foreach(_frontend cli hydra)
            add_test(NAME prism_scene_features_sss_fallback_${_frontend}
                COMMAND prism_scene_features_test sss_fallback "${prism_parity_sss_fallback_dir}/${_frontend}/image.exr")
            set_tests_properties(prism_scene_features_sss_fallback_${_frontend} PROPERTIES
                FIXTURES_REQUIRED prism_parity_sss_fallback)
        endforeach()
    endif()
    # prism:geometry:subdivisionLevel from the render settings and prism_hydra_render's
    # --subdivision-level; the CLI against the delegate below.
    set(_prism_subdivision "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/subdivision_level.usda")
    foreach(_case "hull;/Render/Hull;12;" "default;/Render/Default;192;" "option;/Render/Hull;48;--subdivision-level;1")
        list(GET _case 0 _name)
        list(GET _case 1 _settings)
        list(GET _case 2 _triangles)
        list(SUBLIST _case 3 -1 _options)
        add_test(NAME prism_hydra_subdivision_level_${_name}
            COMMAND prism_hydra_render "${_prism_subdivision}" /World/Camera
                "${CMAKE_BINARY_DIR}/hydra/subdivision_${_name}.exr" 32 32 4 ${_prism_fixed_sampling}
                --render-settings ${_settings} ${_options})
        set_tests_properties(prism_hydra_subdivision_level_${_name} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
            PASS_REGULAR_EXPRESSION "Render stat triangleCount: ${_triangles}[^0-9]")
    endforeach()
    # The standalone loader's scene features at the delegate's level
    # (docs/site/usd_support.md): subdivision at the render settings'
    # level and the option's, ...
    foreach(_case "hull;/Render/Hull;" "default;/Render/Default;" "option;/Render/Hull;--subdivision-level;1")
        list(GET _case 0 _name)
        list(GET _case 1 _settings)
        list(SUBLIST _case 2 -1 _options)
        prism_add_parity_fixture(NAME subdivision_${_name} SCENE tests/hydra/fixtures/subdivision_level.usda
            WIDTH 32 HEIGHT 32 SPP 4 ARGS --render-settings ${_settings} ${_options})
    endforeach()
    # Subdivision topology that cannot be refined (counts longer than the indices): both
    # front ends render the unrefined mesh without crashing, and warn once each, with the
    # prim path, that the topology is invalid and that its malformed face was skipped (a
    # Hydra render syncs more than once).
    set(_prism_invalid_subdivision
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/subdivision_invalid_topology.usda")
    foreach(_loader cli hydra)
        if(_loader STREQUAL cli)
            set(_loader_exe $<TARGET_FILE:PrismRT>)
        else()
            set(_loader_exe $<TARGET_FILE:prism_hydra_render>)
        endif()
        foreach(_warning "topology|has invalid subdivision topology" "faces|</World/Cube> skipped 1 malformed faces")
            string(REPLACE "|" ";" _fields "${_warning}")
            list(GET _fields 0 _what)
            list(GET _fields 1 _needle)
            set(_test prism_${_loader}_subdivision_invalid_${_what})
            # A folder per test: tests may run at the same time.
            set(_out "${CMAKE_BINARY_DIR}/subdivision_invalid_topology/${_loader}_${_what}")
            if(_loader STREQUAL cli)
                set(_loader_args "--scene;${_prism_invalid_subdivision};--camera;/World/Camera;--width;32;--height;32;--spp;4;--device;cpu;${_prism_fixed_sampling};--seed;0;--output;${_out}/image.exr")
            else()
                set(_loader_args "${_prism_invalid_subdivision};/World/Camera;${_out}/image.exr;32;32;4;${_prism_fixed_sampling}")
            endif()
            add_test(NAME ${_test}
                COMMAND ${CMAKE_COMMAND} -DEXE=${_loader_exe} "-DARGS=${_loader_args}" "-DNEEDLE=${_needle}" -DCOUNT=1
                    -DOUTPUT=${_out}
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/count_log_text.cmake)
            set_tests_properties(${_test} PROPERTIES ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
        endforeach()
    endforeach()
    prism_add_parity_fixture(NAME subdivision_invalid_topology
        SCENE tests/hydra/fixtures/subdivision_invalid_topology.usda WIDTH 32 HEIGHT 32 SPP 4)
    # Inverted, unbounded and negative clipping ranges, repaired alike by both
    # front ends (the quad renders through each camera).
    foreach(_camera Inverted InfiniteFar NegativeNear ZeroNear)
        string(TOLOWER "${_camera}" _name)
        prism_add_parity_fixture(NAME clipping_range_${_name}
            SCENE tests/hydra/fixtures/clipping_range_repair.usda CAMERA /World/${_camera} WIDTH 32 HEIGHT 32 SPP 4)
    endforeach()
    # UsdSkel skinning on native instances (the skeleton inside the prototype).
    prism_add_parity_fixture(NAME skel_instanced
        SCENE tests/hydra/fixtures/skel_instanced.usda CAMERA /World/Camera WIDTH 64 HEIGHT 48 SPP 4)
    # Meshes with an empty faceVertexCounts: no faces in either front end.
    prism_add_parity_fixture(NAME empty_face_counts
        SCENE tests/hydra/fixtures/empty_face_counts.usda WIDTH 64 HEIGHT 32 SPP 4)
    # A face count beyond the face vertex indices: the face is skipped.
    prism_add_parity_fixture(NAME huge_face_count
        SCENE tests/hydra/fixtures/huge_face_count.usda WIDTH 64 HEIGHT 32 SPP 4)
    # Displacement by the materials of geometry subsets, next to faces without it, ...
    prism_add_parity_fixture(NAME displacement_subsets SCENE tests/hydra/fixtures/displacement_subsets.usda
        WIDTH 96 HEIGHT 64)
    # ... on black boxes with an emitter inside: they stay closed, so nothing is lit.
    prism_add_parity_fixture(NAME displacement_subsets_closed SCENE tests/hydra/fixtures/displacement_subsets_closed.usda
        NO_DOME ALLOW_BLACK WIDTH 144 HEIGHT 96)
    foreach(_frontend IN ITEMS cli hydra)
        add_test(NAME prism_parity_displacement_subsets_closed_${_frontend}_black
            COMMAND prism_compare_images "${prism_parity_displacement_subsets_closed_dir}/${_frontend}/image.exr"
                --expect-mean 0 --mean-tolerance 0 --max-value 0)
        set_tests_properties(prism_parity_displacement_subsets_closed_${_frontend}_black PROPERTIES
            FIXTURES_REQUIRED prism_parity_displacement_subsets_closed)
    endforeach()
    # ... load-time displacement and implicit surfaces (refined), a UsdPreviewSurface
    # emitter on refined meshes, mesh holes, leftHanded and mirrored meshes,
    # GeomSubset bindings, uniform and constant normals, purposes (both
    # includedPurposes) and visibility, ...
    prism_add_parity_fixture(NAME displacement SCENE tests/hydra/fixtures/displacement.usda)
    # The same with prism:geometry:sharedTangents on (--shared-tangents true in both).
    prism_add_parity_fixture(NAME displacement_shared_tangents SCENE tests/hydra/fixtures/displacement.usda
        ARGS --shared-tangents true)
    # auto merges as on does, and never holds more vertices, triangles or meshes than off.
    add_test(NAME prism_shared_tangents_groups
        COMMAND ${CMAKE_COMMAND} -DRENDER=$<TARGET_FILE:prism_hydra_render>
            -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/shared_tangents_groups.usda
            -DOUT=${CMAKE_BINARY_DIR}/shared_tangents_groups -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/mesh/shared_tangents_stats.cmake)
    set_tests_properties(prism_shared_tangents_groups PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
    # Face-varying UVs (the CLI's polygon conversion has one vertex per corner there): vertex counts of
    # the SDK per mode, and CLI against Hydra with the switch on and auto.
    add_executable(prism_polygon_shared_tangents_test tests/unit/mesh/polygon_shared_tangents_test.cpp)
    target_link_libraries(prism_polygon_shared_tangents_test PRIVATE PrismRT::core)
    add_test(NAME prism_polygon_shared_tangents_test COMMAND prism_polygon_shared_tangents_test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/shared_tangents_facevarying.usda")
    set_tests_properties(prism_polygon_shared_tangents_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
    prism_add_parity_fixture(NAME facevarying_shared_tangents SCENE tests/hydra/fixtures/shared_tangents_facevarying.usda
        ARGS --shared-tangents on)
    prism_add_parity_fixture(NAME facevarying_shared_tangents_auto SCENE tests/hydra/fixtures/shared_tangents_facevarying.usda
        ARGS --shared-tangents auto)
    # Averaged tangents by default on smooth polygon meshes: UVs per point and per corner, mirrored
    # ones, and polygons, under a material that shows the tangent.
    prism_add_parity_fixture(NAME averaged_tangents SCENE tests/hydra/fixtures/averaged_tangents.usda
        WIDTH 96 HEIGHT 64)
    prism_add_parity_fixture(NAME implicit_surfaces SCENE tests/hydra/fixtures/implicit_surfaces.usda)
    # A dome's lat-long map read through USD's asset system: inside a usdz package, like a map a
    # resolver plugin serves from memory, it gives the image of the same map as a loose file.
    prism_add_parity_fixture(NAME dome_loose SCENE tests/hydra/fixtures/dome_assets/scene_loose.usda
        WIDTH 96 HEIGHT 96 SPP 16)
    prism_add_parity_fixture(NAME dome_usdz SCENE tests/hydra/fixtures/dome_assets/scene_usdz.usda
        WIDTH 96 HEIGHT 96 SPP 16)
    foreach(_loader cli hydra)
        add_test(NAME prism_dome_usdz_${_loader}_equals_loose
            COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/parity/dome_loose/${_loader}/image.exr"
                "${CMAKE_BINARY_DIR}/parity/dome_usdz/${_loader}/image.exr" --exact)
        set_tests_properties(prism_dome_usdz_${_loader}_equals_loose PROPERTIES
            FIXTURES_REQUIRED "prism_parity_dome_loose;prism_parity_dome_usdz")
    endforeach()
    # Cube, cylinder, cone, capsule and plane under non-uniform scales: both loaders tessellate
    # them alike and give the cube flat faces and the curved shapes smooth normals. The loaders
    # sample the lights in another order: noise, not bias.
    prism_add_parity_fixture(NAME implicit_shapes SCENE tests/hydra/fixtures/implicit_shapes.usda
        WIDTH 96 HEIGHT 64 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.02)
    # A rotated, non-uniformly scaled cube is the picture of the same cube authored as a mesh of
    # flat faces (the mesh of a cube's shared corners shades it as if its edges were rounded).
    prism_add_parity_fixture(NAME implicit_cube SCENE tests/hydra/fixtures/implicit_cube.usda
        WIDTH 64 HEIGHT 64 SPP 32 TOLERANCE 0.02 MEAN_TOLERANCE 0.02)
    add_test(NAME prism_implicit_cube_reference_render
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/implicit_cube_reference.usda"
            --camera /World/Camera --width 64 --height 64 --spp 32 ${_prism_fixed_sampling} --seed 0
            --device cpu --output "${CMAKE_BINARY_DIR}/parity/implicit_cube/reference.exr")
    set_tests_properties(prism_implicit_cube_reference_render PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
        FIXTURES_SETUP prism_implicit_cube_reference)
    foreach(_loader cli hydra)
        add_test(NAME prism_implicit_cube_${_loader}_matches_reference
            COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/parity/implicit_cube/${_loader}/image.exr"
                "${CMAKE_BINARY_DIR}/parity/implicit_cube/reference.exr" --tolerance 0.02 --mean-tolerance 0.02)
        set_tests_properties(prism_implicit_cube_${_loader}_matches_reference PROPERTIES
            FIXTURES_REQUIRED "prism_parity_implicit_cube;prism_implicit_cube_reference")
    endforeach()
    prism_add_parity_fixture(NAME emissive SCENE tests/hydra/fixtures/emissive.usda NO_DOME)
    # The CLI's --env FILE lights like an untransformed USD dome of FILE at
    # intensity 1 (no extra factor of two): --env, which replaces the scene's
    # dome, against Hydra's dome and against the CLI's own dome.
    prism_add_parity_fixture(NAME env_dome SCENE tests/hydra/fixtures/env_dome.usda
        CLI_ARGS --env "${CMAKE_CURRENT_SOURCE_DIR}/tests/gltf/studio_env.hdr" --max-sample-radiance 0 --max-indirect-radiance 0
        HYDRA_ARGS --sample-clamp 0 --indirect-clamp 0)
    add_test(NAME prism_parity_env_dome_cli_dome
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/env_dome.usda"
            --camera /World/Camera --width 64 --height 64 --spp 16 --device cpu ${_prism_fixed_sampling}
            --max-sample-radiance 0 --max-indirect-radiance 0 --output "${prism_parity_env_dome_dir}/cli/dome.exr")
    set_tests_properties(prism_parity_env_dome_cli_dome PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu" FIXTURES_SETUP prism_parity_env_dome)
    add_test(NAME prism_parity_env_dome_cli_dome_match
        COMMAND prism_compare_images "${prism_parity_env_dome_dir}/cli/dome.exr"
            "${prism_parity_env_dome_dir}/cli/image.exr")
    set_tests_properties(prism_parity_env_dome_cli_dome_match PROPERTIES FIXTURES_REQUIRED prism_parity_env_dome)
    # A colour-space-tagged constant on gltf_pbr's uniform attenuation_color
    # compiles (DocumentLoader converts it into the working space; the varying
    # transform MaterialX generates did not compile), in both frontends, and
    # equals the same colours authored untagged in ACEScg, the second material
    # included (a template bound it unconverted: NRMSE 0.017). Within float
    # rounding: the untagged materials share a template, the tagged ones
    # compile separately with folded parameters.
    prism_add_parity_fixture(NAME gltf_uniform_colorspace SCENE tests/hydra/fixtures/gltf_uniform_colorspace.usda
        ARGS --working-space acescg)
    set_tests_properties(prism_parity_gltf_uniform_colorspace_cli prism_parity_gltf_uniform_colorspace_hydra
        PROPERTIES FAIL_REGULAR_EXPRESSION "magenta error material;C219")
    add_test(NAME prism_parity_gltf_uniform_colorspace_converted
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/gltf_uniform_colorspace_converted.usda"
            --camera /World/Camera --width 64 --height 64 --spp 16 --device cpu ${_prism_fixed_sampling}
            --working-space acescg --output "${prism_parity_gltf_uniform_colorspace_dir}/cli/converted.exr")
    set_tests_properties(prism_parity_gltf_uniform_colorspace_converted PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu" FIXTURES_SETUP prism_parity_gltf_uniform_colorspace
        FAIL_REGULAR_EXPRESSION "magenta error material")
    add_test(NAME prism_parity_gltf_uniform_colorspace_converted_exact
        COMMAND prism_compare_images "${prism_parity_gltf_uniform_colorspace_dir}/cli/converted.exr"
            "${prism_parity_gltf_uniform_colorspace_dir}/cli/image.exr" --tolerance 1e-5)
    set_tests_properties(prism_parity_gltf_uniform_colorspace_converted_exact PROPERTIES
        FIXTURES_REQUIRED prism_parity_gltf_uniform_colorspace)
    foreach(_settings Default Proxy)
        string(TOLOWER "${_settings}" _name)
        prism_add_parity_fixture(NAME mesh_features_${_name} SCENE tests/hydra/fixtures/mesh_features.usda
            WIDTH 96 HEIGHT 64 ARGS --render-settings /Render/${_settings})
    endforeach()
    # ... overlapping GeomSubsets: a later subset without a (resolvable)
    # material leaves the faces of an earlier one as they were, ...
    prism_add_parity_fixture(NAME overlapping_subsets SCENE tests/hydra/fixtures/overlapping_subsets.usda
        WIDTH 96 HEIGHT 48)
    # ... bindings the CLI resolves once its materials compiled (beside the
    # scene's commit): materials sharing one program, subsets over a mesh
    # material, a sphere and a displayColor fallback, ...
    prism_add_parity_fixture(NAME deferred_material_bindings SCENE tests/hydra/fixtures/deferred_material_bindings.usda
        WIDTH 96 HEIGHT 64)
    # ... PointInstancers (nested, invisibleIds) of implicit cubes, native
    # instances with their own bindings, per-instance primvars for MDL scene
    # data lookups (geompropvalue), ...
    prism_add_parity_fixture(NAME instances SCENE tests/hydra/fixtures/instances.usda)
    prism_add_parity_fixture(NAME instance_primvars SCENE tests/hydra/fixtures/instance_primvars.usda)
    # Unlisted prims under a PointInstancer draw in neither loader.
    prism_add_parity_fixture(NAME pointinstancer_unlisted SCENE tests/hydra/fixtures/pointinstancer_unlisted.usda)
    prism_add_parity_fixture(NAME subdivision_face_varying
        SCENE tests/hydra/fixtures/subdivision_face_varying.usda)
    # Lights in instanced prototypes light once per visible instance: each
    # scene in both loaders, and against a twin with the lamps placed one by one.
    foreach(_scene instanced_lights instanced_lights_nested instanced_linking)
        foreach(_twin "" _authored)
            prism_add_parity_fixture(NAME ${_scene}${_twin} SCENE tests/hydra/fixtures/${_scene}${_twin}.usda
                NO_DOME WIDTH 96 HEIGHT 64)
        endforeach()
        add_test(NAME prism_parity_${_scene}_as_authored
            COMMAND prism_compare_images "${prism_parity_${_scene}_authored_dir}/cli/image.exr"
                "${prism_parity_${_scene}_dir}/cli/image.exr" --tolerance 0.01)
        set_tests_properties(prism_parity_${_scene}_as_authored PROPERTIES
            FIXTURES_REQUIRED "prism_parity_${_scene};prism_parity_${_scene}_authored")
    endforeach()
    foreach(_device vulkan metal)
        string(TOUPPER "${_device}" _upper)
        if(PRISM_ENABLE_${_upper})
            prism_add_parity_fixture(NAME instanced_lights_${_device} SCENE tests/hydra/fixtures/instanced_lights.usda
                NO_DOME WIDTH 96 HEIGHT 64 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 CLI_DEVICE ${_device})
            foreach(_scene instanced_lights_nested instanced_linking)
                prism_add_parity_fixture(NAME ${_scene}_${_device} SCENE tests/hydra/fixtures/${_scene}.usda
                    NO_DOME WIDTH 96 HEIGHT 64 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 HYDRA_DEVICE ${_device})
            endforeach()
        endif()
    endforeach()
    # The prototype panel and its two instances overlap in one plane: which
    # surface wins there depends on each loader's geometry (the CLI keeps
    # uninstanced meshes in world space), so they differ at those pixels only.
    prism_add_parity_fixture(NAME native_instance_bindings SCENE tests/hydra/fixtures/native_instance_bindings.usda
        TOLERANCE 0.03 MEAN_TOLERANCE 0.002)
    # Native instances in the prototypes of a PointInstancer that moves over the shutter.
    prism_add_parity_fixture(NAME pointinstancer_native_prototypes
        SCENE tests/hydra/fixtures/pointinstancer_native_prototypes.usda ARGS --time 1 NO_DOME)
    if(TARGET prism_scene_features_test)
        foreach(_frontend cli hydra)
            add_test(NAME prism_scene_features_instance_primvars_${_frontend}
                COMMAND prism_scene_features_test instance_primvars
                    "${prism_parity_instance_primvars_dir}/${_frontend}/image.exr")
            set_tests_properties(prism_scene_features_instance_primvars_${_frontend} PROPERTIES
                FIXTURES_REQUIRED prism_parity_instance_primvars)
        endforeach()
    endif()
    # ... object space: MaterialX position, normal, tangent and viewdirection
    # with space "object" and the transformpoint, transformvector and
    # transformnormal nodes, on rotated, non-uniformly scaled meshes (flattened
    # into world space by the CLI), PointInstancer instances and spheres,
    # checked against each object's transform; the same objects moving and
    # turning under motion blur (the values follow them over the shutter); and
    # on translated, uniformly scaled spheres with Hydra's sphere batching.
    # On Vulkan by both material layouts too (the megakernel and callable
    # programs), and on Metal, each against the CPU's.
    set(_prism_object_space_args --max-depth 1 --working-space lin_rec709)
    prism_add_parity_fixture(NAME object_space SCENE tests/hydra/fixtures/object_space.usda
        WIDTH 192 HEIGHT 224 SPP 16 NO_DOME ARGS ${_prism_object_space_args})
    prism_add_parity_fixture(NAME object_space_motion SCENE tests/hydra/fixtures/object_space_motion.usda
        WIDTH 384 HEIGHT 448 SPP 512 NO_DOME ARGS ${_prism_object_space_args} --time 1)
    prism_add_parity_fixture(NAME object_space_spheres SCENE tests/hydra/fixtures/object_space_spheres.usda
        WIDTH 192 HEIGHT 224 SPP 16 ARGS ${_prism_object_space_args} HYDRA_ARGS --sphere-batching)
    if(TARGET prism_scene_features_test)
        # name|width|height|samples|the GPU render's frontend (the motion
        # fixture's pixels are smaller: enough of them see one face over the
        # whole shutter)
        foreach(_case IN ITEMS "object_space|192|224|16|cli" "object_space_motion|384|448|512|cli"
                               "object_space_spheres|192|224|16|hydra")
            string(REPLACE "|" ";" _fields "${_case}")
            list(GET _fields 0 _name)
            list(GET _fields 1 _width)
            list(GET _fields 2 _height)
            list(GET _fields 3 _spp)
            list(GET _fields 4 _gpu_frontend)
            set(_dir "${prism_parity_${_name}_dir}")
            set(_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_name}.usda")
            set(_extra)
            if(_name STREQUAL "object_space_motion")
                set(_extra --time 1)
            endif()
            # The emitters of the first two scenes drop the command line's dome;
            # the spheres scene has none and keeps it.
            if(NOT _name STREQUAL "object_space_spheres")
                list(APPEND _extra --default-dome false)
            endif()
            foreach(_frontend cli hydra)
                add_test(NAME prism_scene_features_${_name}_${_frontend}
                    COMMAND prism_scene_features_test ${_name} "${_dir}/${_frontend}/image.exr")
                set_tests_properties(prism_scene_features_${_name}_${_frontend} PROPERTIES
                    FIXTURES_REQUIRED prism_parity_${_name})
            endforeach()
            # GPU variants: test-name suffix|device|image folder|PRISM_VULKAN_CALLABLES
            # (Metal runs the megakernel layout only).
            set(_gpu_variants)
            if(PRISM_ENABLE_VULKAN)
                list(APPEND _gpu_variants "kernel_vulkan|vulkan|vulkan_kernel|0" "callables_vulkan|vulkan|vulkan_callables|1")
            endif()
            if(PRISM_ENABLE_METAL)
                list(APPEND _gpu_variants "metal|metal|metal|0")
            endif()
            if(NOT _gpu_variants)
                continue()
            endif()
            # The GPU's reference: the CPU's image, for motion blur with the GPU's estimator
            # (PRISM_MOTION_TIME=pass: every pixel of a sample index at one instant).
            set(_reference "${_dir}/${_gpu_frontend}/image.exr")
            set(_reference_fixture prism_parity_${_name})
            if(_name STREQUAL "object_space_motion")
                set(_reference "${_dir}/cpu_pass/image.exr")
                set(_reference_fixture prism_${_name}_cpu_pass)
                add_test(NAME prism_scene_features_${_name}_render_cpu_pass
                    COMMAND PrismRT --scene "${_scene}" --camera /World/Camera --width ${_width} --height ${_height}
                        --spp ${_spp} --device cpu ${_prism_fixed_sampling} --seed 0
                        ${_prism_object_space_args} ${_extra} --output "${_reference}")
                set_tests_properties(prism_scene_features_${_name}_render_cpu_pass PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu;PRISM_MOTION_TIME=pass"
                    FIXTURES_SETUP ${_reference_fixture})
            endif()
            foreach(_variant IN LISTS _gpu_variants)
                string(REPLACE "|" ";" _variant_fields "${_variant}")
                list(GET _variant_fields 0 _suffix)
                list(GET _variant_fields 1 _device)
                list(GET _variant_fields 2 _folder)
                list(GET _variant_fields 3 _callables)
                set(_environment "${_prism_test_environment};PRISM_DEVICE=${_device}")
                if(_device STREQUAL "vulkan")
                    string(APPEND _environment ";PRISM_VULKAN_CALLABLES=${_callables}")
                endif()
                set(_image "${_dir}/${_folder}/image.exr")
                set(_render prism_scene_features_${_name}_render_${_suffix})
                if(_gpu_frontend STREQUAL "hydra")
                    add_test(NAME ${_render}
                        COMMAND prism_hydra_render "${_scene}" /World/Camera "${_image}" ${_width} ${_height} ${_spp}
                            ${_prism_fixed_sampling} --seed 0 ${_prism_object_space_args} ${_extra} --sphere-batching)
                else()
                    add_test(NAME ${_render}
                        COMMAND PrismRT --scene "${_scene}" --camera /World/Camera --width ${_width} --height ${_height}
                            --spp ${_spp} --device ${_device} ${_prism_fixed_sampling} --seed 0
                            ${_prism_object_space_args} ${_extra} --output "${_image}")
                endif()
                set_tests_properties(${_render} PROPERTIES
                    ENVIRONMENT "${_environment}"
                    FIXTURES_SETUP prism_${_name}_${_suffix}
                    FAIL_REGULAR_EXPRESSION
                        "magenta error material;cannot render the scene on the GPU;does not render motion blur")
                add_test(NAME prism_scene_features_${_name}_${_suffix}
                    COMMAND prism_scene_features_test ${_name} "${_image}")
                set_tests_properties(prism_scene_features_${_name}_${_suffix} PROPERTIES
                    FIXTURES_REQUIRED prism_${_name}_${_suffix})
                add_test(NAME prism_scene_features_${_name}_${_suffix}_match
                    COMMAND prism_compare_images "${_reference}" "${_image}" --tolerance 0.01)
                set_tests_properties(prism_scene_features_${_name}_${_suffix}_match PROPERTIES
                    FIXTURES_REQUIRED "${_reference_fixture};prism_${_name}_${_suffix}")
            endforeach()
        endforeach()
    endif()
    # ... light and shadow linking (spatial light selection weighs the lights
    # at each shading point, so the loaders' slightly different geometry
    # picks lights differently: noise, the mean agrees), ...
    prism_add_parity_fixture(NAME linking SCENE tests/hydra/fixtures/linking.usda
        TOLERANCE 0.02 MEAN_TOLERANCE 0.002)
    # ... animated attributes, transforms and skinning at a time (--time).
    # animated: the CLI keeps vertex-interpolated texture coordinates per
    # point, so its tangent frames are smoothed where the delegate's are per
    # triangle; the sampled directions differ (noise, the mean agrees).
    prism_add_parity_fixture(NAME animated_time SCENE tests/hydra/fixtures/animated.usda ARGS --time 2
        TOLERANCE 0.03 MEAN_TOLERANCE 0.002)
    prism_add_parity_fixture(NAME animated_xform_time SCENE tests/hydra/fixtures/animated_xform.usda ARGS --time 2)
    foreach(_time 1 2)
        prism_add_parity_fixture(NAME skinned_${_time} SCENE tests/hydra/fixtures/skinned.usda ARGS --time ${_time})
    endforeach()
    # Skinned normals: Hydra gets them only when OpenUSD computes them, which is off by default.
    prism_add_parity_fixture(NAME skel_normals SCENE tests/hydra/fixtures/skel_normals.usda
        ENV USDSKELIMAGING_ENABLE_NORMAL_COMPUTATIONS=1)
    # The same meshes without a skeleton, already posed (or turned by their transform), render alike.
    set(_prism_skel_normals_dir "${CMAKE_BINARY_DIR}/skel_normals")
    foreach(_pair skel_normals:posed skel_normals_per_face:posed motion_skel_normals:xform)
        string(REPLACE ":" ";" _parts "${_pair}")
        list(GET _parts 0 _name)
        list(GET _parts 1 _reference)
        foreach(_scene ${_name} ${_name}_${_reference})
            add_test(NAME prism_${_scene}_render
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_scene}.usda"
                    --camera /World/Camera --width 64 --height 64 --spp 16 ${_prism_fixed_sampling} --seed 0 --time 1
                    --device cpu --output "${_prism_skel_normals_dir}/${_scene}.exr")
            set_tests_properties(prism_${_scene}_render PROPERTIES ENVIRONMENT "${_prism_test_environment}"
                FIXTURES_SETUP prism_${_name}_${_reference})
        endforeach()
        add_test(NAME prism_${_name}_${_reference}_match
            COMMAND prism_compare_images "${_prism_skel_normals_dir}/${_name}.exr"
                "${_prism_skel_normals_dir}/${_name}_${_reference}.exr" --tolerance 0.01)
        set_tests_properties(prism_${_name}_${_reference}_match PROPERTIES
            FIXTURES_REQUIRED prism_${_name}_${_reference})
    endforeach()
    # Two meshes of skel_normals_per_face.usda have normals that UsdSkel cannot skin: one warning.
    add_test(NAME prism_skel_normals_warning
        COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:PrismRT>
            "-DARGS=--scene;${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/skel_normals_per_face.usda;--camera;/World/Camera;--width;8;--height;8;--spp;1;--device;cpu;--output;${_prism_skel_normals_dir}/warning.exr"
            "-DNEEDLE=UsdSkel cannot skin" -DCOUNT=1
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/count_log_text.cmake)
    set_tests_properties(prism_skel_normals_warning PROPERTIES ENVIRONMENT "${_prism_test_environment}")
    # Camera exposure, and prim, element and instance ids.
    prism_add_parity_fixture(NAME camera_exposure SCENE tests/hydra/fixtures/camera_exposure.usda)
    prism_add_parity_fixture(NAME id_aovs SCENE tests/hydra/fixtures/id_aovs.usda PRODUCTS id_aovs.exr
        EXACT_LAYERS id_aovs.exr:ElementId id_aovs.exr:InstanceId RELABEL_LAYERS id_aovs.exr:PrimId)
    # Prototypes outside their instancers, listed by two: every copy, those drawn in place
    # included, has ids and motion of its own.
    prism_add_parity_fixture(NAME pointinstancer_in_place SCENE tests/hydra/fixtures/pointinstancer_in_place.usda
        PRODUCTS ids.exr EXACT_LAYERS ids.exr:InstanceId RELABEL_LAYERS ids.exr:PrimId ARGS --time 1)
    # Prototypes below an `over` draw in both, only as copies.
    prism_add_parity_fixture(NAME pointinstancer_over_prototypes
        SCENE tests/hydra/fixtures/pointinstancer_over_prototypes.usda ARGS --time 1)
    # Light AOVs and world positions (docs/hydra.md, "Light AOVs"): each layer
    # of both loaders (and of the CLI on Vulkan) agrees; prism_scene_features_test
    # checks the sum (diffuse + specular + emission = colour), the lobes, the
    # albedo through delta bounces and the multi-part EXR of each render.
    set(_prism_light_aov_layers)
    foreach(_layer Albedo Diffuse Specular Emission)
        list(APPEND _prism_light_aov_layers light_aovs.exr:${_layer})
    endforeach()
    set(_prism_light_aov_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_light_aov_devices vulkan)
    endif()
    foreach(_device IN LISTS _prism_light_aov_devices)
        set(_tag "")
        set(_albedo_tolerance)
        if(_device STREQUAL "vulkan")
            set(_tag _vulkan)
            # The closed room's long paths diverge between the devices: noise
            # in the colour (NRMSE 0.013), the mean agrees within 0.03%.
            set(_albedo_tolerance TOLERANCE 0.03 MEAN_TOLERANCE 0.002)
        endif()
        set(_fixture light_aovs${_tag})
        set(_albedo light_aovs_albedo${_tag})
        prism_add_parity_fixture(NAME ${_fixture} SCENE tests/hydra/fixtures/light_aovs.usda CLI_DEVICE ${_device}
            PRODUCTS light_aovs.exr light_aovs_parts.exr LAYERS ${_prism_light_aov_layers}
            EXACT_LAYERS light_aovs.exr:Position)
        prism_add_parity_fixture(NAME ${_albedo} SCENE tests/hydra/fixtures/light_aovs_albedo.usda
            CLI_DEVICE ${_device} PRODUCTS light_aovs_albedo.exr LAYERS light_aovs_albedo.exr:Albedo
            ${_albedo_tolerance})
        if(TARGET prism_scene_features_test)
            set(_frontends cli hydra)
            if(_device STREQUAL "vulkan")
                set(_frontends cli)
            endif()
            foreach(_frontend IN LISTS _frontends)
                set(_dir "${prism_parity_${_fixture}_dir}/${_frontend}")
                set(_suffix ${_frontend})
                if(_device STREQUAL "vulkan")
                    set(_suffix vulkan)
                endif()
                add_test(NAME prism_scene_features_light_aovs_${_suffix}
                    COMMAND prism_scene_features_test light_aovs "${_dir}/light_aovs.exr")
                add_test(NAME prism_scene_features_exr_parts_${_suffix}
                    COMMAND prism_scene_features_test exr_parts "${_dir}/light_aovs.exr" "${_dir}/light_aovs_parts.exr")
                set_tests_properties(prism_scene_features_light_aovs_${_suffix} prism_scene_features_exr_parts_${_suffix}
                    PROPERTIES FIXTURES_REQUIRED prism_parity_${_fixture})
                add_test(NAME prism_scene_features_light_aovs_albedo_${_suffix}
                    COMMAND prism_scene_features_test light_aovs_albedo
                        "${prism_parity_${_albedo}_dir}/${_frontend}/light_aovs_albedo.exr")
                set_tests_properties(prism_scene_features_light_aovs_albedo_${_suffix}
                    PROPERTIES FIXTURES_REQUIRED prism_parity_${_albedo})
            endforeach()
        endif()
    endforeach()
    # Denoising (docs/denoising.md): the denoiser on synthetic images; 16 spp
    # denoised against a 4096 spp reference of a room with textures, glass
    # and a mirror (the CLI, CPU and the Vulkan device's CPU fallback); the
    # CLI's prism:denoise:enabled (replace) writing the denoised colour; both loaders'
    # denoised RenderVars (one part and a part per var); the delegate
    # denoising every few passes (prism:denoise:interval).
    if(PRISM_ENABLE_OIDN)
        add_executable(prism_denoise_test tests/unit/devices/denoise.cpp)
        # OIDN itself too: the test compares with OIDN's CPU device directly
        # (prism links it privately on macOS).
        target_link_libraries(prism_denoise_test PRIVATE PrismRT::core OpenImageDenoise)
        add_test(NAME prism_denoise_test COMMAND prism_denoise_test)
        # The denoiser's memory limit, in a process of its own (it reads OIDN's report).
        add_test(NAME prism_denoise_memory COMMAND prism_denoise_test --memory)
        set(_prism_denoise_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/denoise.usda")
        set(_prism_denoise_dir "${CMAKE_BINARY_DIR}/denoise")
        set(_prism_denoise_view --camera /World/Camera --width 96 --height 64 --max-depth 12 --no-progress
            ${_prism_fixed_sampling})
        add_test(NAME prism_denoise_reference
            COMMAND PrismRT --scene "${_prism_denoise_scene}" ${_prism_denoise_view} --spp 4096 --device cpu
                --output "${_prism_denoise_dir}/reference.exr")
        set_tests_properties(prism_denoise_reference PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_denoise_reference)
        set(_prism_denoise_devices cpu)
        if(PRISM_ENABLE_VULKAN)
            list(APPEND _prism_denoise_devices vulkan)
        endif()
        if(PRISM_ENABLE_METAL)
            list(APPEND _prism_denoise_devices metal)
        endif()
        # The delegate asks for the light AOVs from its first pass: their kernel
        # variant compiles alongside the scene's kernel.
        if(PRISM_ENABLE_VULKAN AND TARGET prism_hydra_render)
            add_test(NAME prism_hydra_light_aov_kernel_alongside_vulkan
                COMMAND ${CMAKE_COMMAND} -DRENDER=$<TARGET_FILE:prism_hydra_render> "-DSCENE=${_prism_denoise_scene}"
                    "-DCACHE=${_prism_denoise_dir}/alongside_cache" "-DOUT=${_prism_denoise_dir}/alongside"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/light_aov_kernel_alongside.cmake")
            set_tests_properties(prism_hydra_light_aov_kernel_alongside_vulkan PROPERTIES
                ENVIRONMENT "${_prism_test_environment}" TIMEOUT 900)
            # A broken kernel and a broken light AOV variant show in the stats.
            add_test(NAME prism_hydra_gpu_shader_failure_vulkan
                COMMAND ${CMAKE_COMMAND} -DRENDER=$<TARGET_FILE:prism_hydra_render> "-DSCENE=${_prism_denoise_scene}"
                    "-DCACHE=${_prism_denoise_dir}/shader_failure_cache" "-DOUT=${_prism_denoise_dir}/shader_failure"
                    -DDEVICE=vulkan -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/gpu_shader_failure.cmake")
            set_tests_properties(prism_hydra_gpu_shader_failure_vulkan PROPERTIES
                ENVIRONMENT "${_prism_test_environment}" TIMEOUT 900)
        endif()
        if(PRISM_ENABLE_METAL AND TARGET prism_hydra_render)
            add_test(NAME prism_hydra_light_aov_kernel_alongside_metal
                COMMAND ${CMAKE_COMMAND} -DRENDER=$<TARGET_FILE:prism_hydra_render> "-DSCENE=${_prism_denoise_scene}"
                    "-DCACHE=${_prism_denoise_dir}/alongside_metal_cache" "-DOUT=${_prism_denoise_dir}/alongside_metal"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/light_aov_kernel_alongside_metal.cmake")
            set_tests_properties(prism_hydra_light_aov_kernel_alongside_metal PROPERTIES
                ENVIRONMENT "${_prism_test_environment}" TIMEOUT 900)
            # The callable layout: its raygen kernel's variant, the callables shared.
            add_test(NAME prism_hydra_light_aov_kernel_alongside_metal_callables
                COMMAND ${CMAKE_COMMAND} -DRENDER=$<TARGET_FILE:prism_hydra_render> "-DSCENE=${_prism_denoise_scene}"
                    "-DCACHE=${_prism_denoise_dir}/alongside_metal_callables_cache"
                    "-DOUT=${_prism_denoise_dir}/alongside_metal_callables"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/light_aov_kernel_alongside_metal.cmake")
            set_tests_properties(prism_hydra_light_aov_kernel_alongside_metal_callables PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_METAL_CALLABLES=1" TIMEOUT 900)
        endif()
        foreach(_device IN LISTS _prism_denoise_devices)
            add_test(NAME prism_denoise_render_${_device}
                COMMAND PrismRT --scene "${_prism_denoise_scene}" ${_prism_denoise_view} --spp 16
                    --device ${_device} --denoise aov --output "${_prism_denoise_dir}/${_device}.exr")
            set_tests_properties(prism_denoise_render_${_device} PROPERTIES
                ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_denoise_${_device})
            add_test(NAME prism_denoise_error_${_device}
                COMMAND prism_denoise_test --error "${_prism_denoise_dir}/reference.exr"
                    "${_prism_denoise_dir}/${_device}.exr" 0.5)
            set_tests_properties(prism_denoise_error_${_device} PROPERTIES
                FIXTURES_REQUIRED "prism_denoise_reference;prism_denoise_${_device}")
        endforeach()
        # The Vulkan device's denoisers. prism_denoise_render_vulkan above
        # runs vk_oidn on the accumulation (tensor cores on NVIDIA); here its
        # generic convolutions (VK_OIDN_COOPMAT=0) and the CPU fallback on
        # host copies (PRISM_GPU_DENOISER=cpu), on the same raw render (the
        # same colour, checked), whose denoised layers must agree with the
        # CPU device's within 1e-2 NRMSE (fp16 tensors; measured 1.5e-3,
        # docs/denoising.md); the delegate on Vulkan (vk_oidn on host
        # images); and the host-image path against OIDN's CPU device on
        # synthetic images, every quality, with and without prefiltering.
        if(PRISM_ENABLE_VULKAN)
            set(_prism_vulkan_denoisers cpu)
            if(PRISM_ENABLE_VK_OIDN)
                set_tests_properties(prism_denoise_render_vulkan PROPERTIES FAIL_REGULAR_EXPRESSION "on host copies")
                list(APPEND _prism_vulkan_denoisers generic)
            endif()
            foreach(_variant IN LISTS _prism_vulkan_denoisers)
                if(_variant STREQUAL "generic")
                    set(_env "VK_OIDN_COOPMAT=0")
                    set(_fail "cooperative matrices|on host copies")
                else()
                    set(_env "PRISM_GPU_DENOISER=cpu")
                    set(_fail "with vk_oidn")
                endif()
                add_test(NAME prism_denoise_render_vulkan_${_variant}
                    COMMAND PrismRT --scene "${_prism_denoise_scene}" ${_prism_denoise_view} --spp 16
                        --device vulkan --denoise aov --output "${_prism_denoise_dir}/vulkan_${_variant}.exr")
                set_tests_properties(prism_denoise_render_vulkan_${_variant} PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};${_env}" FAIL_REGULAR_EXPRESSION "${_fail}"
                    FIXTURES_SETUP prism_denoise_vulkan_${_variant})
                add_test(NAME prism_denoise_error_vulkan_${_variant}
                    COMMAND prism_denoise_test --error "${_prism_denoise_dir}/reference.exr"
                        "${_prism_denoise_dir}/vulkan_${_variant}.exr" 0.5)
                set_tests_properties(prism_denoise_error_vulkan_${_variant} PROPERTIES
                    FIXTURES_REQUIRED "prism_denoise_reference;prism_denoise_vulkan_${_variant}")
            endforeach()
            if(PRISM_ENABLE_VK_OIDN)
                add_test(NAME prism_denoise_vulkan_same_raw
                    COMMAND prism_denoise_test --same "${_prism_denoise_dir}/vulkan.exr" -
                        "${_prism_denoise_dir}/vulkan_cpu.exr" - 0)
                set_tests_properties(prism_denoise_vulkan_same_raw PROPERTIES
                    FIXTURES_REQUIRED "prism_denoise_vulkan;prism_denoise_vulkan_cpu")
                foreach(_variant IN ITEMS "" _generic)
                    add_test(NAME prism_denoise_vulkan${_variant}_matches_cpu
                        COMMAND prism_denoise_test --same "${_prism_denoise_dir}/vulkan${_variant}.exr" denoised
                            "${_prism_denoise_dir}/vulkan_cpu.exr" denoised 1e-2)
                    set_tests_properties(prism_denoise_vulkan${_variant}_matches_cpu PROPERTIES
                        FIXTURES_REQUIRED "prism_denoise_vulkan${_variant};prism_denoise_vulkan_cpu")
                endforeach()
                add_test(NAME prism_denoise_render_hydra_vulkan
                    COMMAND prism_hydra_render "${_prism_denoise_scene}" /World/Camera
                        "${_prism_denoise_dir}/hydra_vulkan.exr" 96 64 16 ${_prism_fixed_sampling}
                        --render-settings /Render/Settings --denoise aov)
                set_tests_properties(prism_denoise_render_hydra_vulkan PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=vulkan"
                    FAIL_REGULAR_EXPRESSION "Render stat denoiser: (OIDN|none)"
                    FIXTURES_SETUP prism_denoise_hydra_vulkan)
                add_test(NAME prism_denoise_error_hydra_vulkan
                    COMMAND prism_denoise_test --error "${_prism_denoise_dir}/reference.exr"
                        "${_prism_denoise_dir}/hydra_vulkan.exr" 0.5)
                set_tests_properties(prism_denoise_error_hydra_vulkan PROPERTIES
                    FIXTURES_REQUIRED "prism_denoise_reference;prism_denoise_hydra_vulkan")
                add_test(NAME prism_denoise_vulkan_test COMMAND prism_denoise_test --vulkan "vk_oidn" 1.5e-2)
                add_test(NAME prism_denoise_vulkan_generic_test
                    COMMAND prism_denoise_test --vulkan "vk_oidn 0.2.0 Vulkan (generic" 1.5e-2)
                set_tests_properties(prism_denoise_vulkan_test prism_denoise_vulkan_generic_test PROPERTIES
                    SKIP_RETURN_CODE 77)
                set_tests_properties(prism_denoise_vulkan_generic_test PROPERTIES
                    ENVIRONMENT "VK_OIDN_COOPMAT=0")
            endif()
            add_test(NAME prism_denoise_vulkan_fallback_test COMMAND prism_denoise_test --vulkan "OIDN" 0)
            set_tests_properties(prism_denoise_vulkan_fallback_test PROPERTIES
                SKIP_RETURN_CODE 77 ENVIRONMENT "PRISM_GPU_DENOISER=cpu")
        endif()
        # The Metal device's denoisers (macOS only), as Vulkan's above.
        # prism_denoise_render_metal runs OIDN's Metal device on the
        # accumulation; prism_denoise_render_metal_cpu the CPU fallback on
        # host copies (PRISM_GPU_DENOISER=cpu), on the same raw render, whose
        # denoised layers must agree within 1e-2 NRMSE (as vk_oidn's); the
        # delegate on Metal (OIDN's Metal device on host images); and the
        # host-image path against OIDN's CPU device on synthetic images.
        if(PRISM_ENABLE_METAL)
            set_tests_properties(prism_denoise_render_metal PROPERTIES FAIL_REGULAR_EXPRESSION "on host copies")
            add_test(NAME prism_denoise_render_metal_cpu
                COMMAND PrismRT --scene "${_prism_denoise_scene}" ${_prism_denoise_view} --spp 16
                    --device metal --denoise aov --output "${_prism_denoise_dir}/metal_cpu.exr")
            set_tests_properties(prism_denoise_render_metal_cpu PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_GPU_DENOISER=cpu"
                FAIL_REGULAR_EXPRESSION "on the GPU with" FIXTURES_SETUP prism_denoise_metal_cpu)
            add_test(NAME prism_denoise_error_metal_cpu
                COMMAND prism_denoise_test --error "${_prism_denoise_dir}/reference.exr"
                    "${_prism_denoise_dir}/metal_cpu.exr" 0.5)
            set_tests_properties(prism_denoise_error_metal_cpu PROPERTIES
                FIXTURES_REQUIRED "prism_denoise_reference;prism_denoise_metal_cpu")
            add_test(NAME prism_denoise_metal_same_raw
                COMMAND prism_denoise_test --same "${_prism_denoise_dir}/metal.exr" -
                    "${_prism_denoise_dir}/metal_cpu.exr" - 0)
            add_test(NAME prism_denoise_metal_matches_cpu
                COMMAND prism_denoise_test --same "${_prism_denoise_dir}/metal.exr" denoised
                    "${_prism_denoise_dir}/metal_cpu.exr" denoised 1e-2)
            set_tests_properties(prism_denoise_metal_same_raw prism_denoise_metal_matches_cpu PROPERTIES
                FIXTURES_REQUIRED "prism_denoise_metal;prism_denoise_metal_cpu")
            add_test(NAME prism_denoise_render_hydra_metal
                COMMAND prism_hydra_render "${_prism_denoise_scene}" /World/Camera
                    "${_prism_denoise_dir}/hydra_metal.exr" 96 64 16 ${_prism_fixed_sampling}
                    --render-settings /Render/Settings --denoise aov)
            set_tests_properties(prism_denoise_render_hydra_metal PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=metal"
                FAIL_REGULAR_EXPRESSION "Render stat denoiser: (.*CPU.*|none)"
                FIXTURES_SETUP prism_denoise_hydra_metal)
            add_test(NAME prism_denoise_error_hydra_metal
                COMMAND prism_denoise_test --error "${_prism_denoise_dir}/reference.exr"
                    "${_prism_denoise_dir}/hydra_metal.exr" 0.5)
            set_tests_properties(prism_denoise_error_hydra_metal PROPERTIES
                FIXTURES_REQUIRED "prism_denoise_reference;prism_denoise_hydra_metal")
            add_test(NAME prism_denoise_metal_test COMMAND prism_denoise_test --metal "OIDN 2.5.1 Metal" 1.5e-2)
            add_test(NAME prism_denoise_metal_fallback_test COMMAND prism_denoise_test --metal "OIDN 2.5.1 CPU" 0)
            set_tests_properties(prism_denoise_metal_test prism_denoise_metal_fallback_test PROPERTIES
                SKIP_RETURN_CODE 77)
            set_tests_properties(prism_denoise_metal_fallback_test PROPERTIES ENVIRONMENT "PRISM_GPU_DENOISER=cpu")
        endif()
        # prism:denoise:enabled in the render settings: the CLI's image is the
        # denoised colour, the same as --denoise aov's layer.
        add_test(NAME prism_denoise_replace_cpu
            COMMAND PrismRT --scene "${_prism_denoise_scene}" ${_prism_denoise_view} --spp 16 --device cpu
                --render-settings /Render/Replace --output "${_prism_denoise_dir}/replace.exr")
        set_tests_properties(prism_denoise_replace_cpu PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_denoise_replace)
        add_test(NAME prism_denoise_replace_matches_cpu
            COMMAND prism_denoise_test --same "${_prism_denoise_dir}/replace.exr" -
                "${_prism_denoise_dir}/cpu.exr" denoised 1e-6)
        set_tests_properties(prism_denoise_replace_matches_cpu PROPERTIES
            FIXTURES_REQUIRED "prism_denoise_replace;prism_denoise_cpu")
        # Both loaders' products; the denoised layers agree like the colours.
        prism_add_parity_fixture(NAME denoise SCENE tests/hydra/fixtures/denoise.usda
            PRODUCTS denoise.exr denoise_parts.exr LAYERS denoise.exr:Denoised denoise.exr:Albedo
            TOLERANCE 0.05 MEAN_TOLERANCE 0.01)
        # prism:denoise:enabled on the active settings prim: the CLI writes the
        # denoised colour as the colour, and the delegate's colour AOV is the
        # denoised colour (the other loader's raw colour would fail these limits).
        prism_add_parity_fixture(NAME denoise_replace SCENE tests/hydra/fixtures/denoise_replace.usda
            PRODUCTS denoise.exr LAYERS denoise.exr:Denoised TOLERANCE 0.05 MEAN_TOLERANCE 0.01)
        add_test(NAME prism_denoise_error_hydra
            COMMAND prism_denoise_test --error "${_prism_denoise_dir}/reference.exr"
                "${prism_parity_denoise_dir}/hydra/denoise.exr" 0.5 Denoised)
        set_tests_properties(prism_denoise_error_hydra PROPERTIES
            FIXTURES_REQUIRED "prism_denoise_reference;prism_parity_denoise")
        # Interval denoises in the delegate, shown before the render converges.
        add_test(NAME prism_denoise_interval_hydra
            COMMAND prism_hydra_render "${_prism_denoise_scene}" /World/Camera
                "${_prism_denoise_dir}/interval.exr" 96 64 32 ${_prism_fixed_sampling}
                --denoise aov --denoise-interval 4)
        set_tests_properties(prism_denoise_interval_hydra PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
            PASS_REGULAR_EXPRESSION "Render stat denoises: ([2-9]|[1-9][0-9])")
    endif()

    # The CLI on Vulkan against the delegate on the CPU: instanced prototypes,
    # placement transforms and instance primvars in the GPU scene.
    if(PRISM_ENABLE_VULKAN)
        prism_add_parity_fixture(NAME instance_primvars_vulkan SCENE tests/hydra/fixtures/instance_primvars.usda
            CLI_DEVICE vulkan)
        # Constant displayColor read through primvar readers in the GPU scene.
        prism_add_parity_fixture(NAME display_color_reader_vulkan SCENE tests/hydra/fixtures/display_color_reader.usda
            CLI_DEVICE vulkan)
        if(TARGET prism_scene_features_test)
            add_test(NAME prism_scene_features_display_color_reader_vulkan
                COMMAND prism_scene_features_test display_color_reader
                    "${prism_parity_display_color_reader_vulkan_dir}/cli/image.exr")
            set_tests_properties(prism_scene_features_display_color_reader_vulkan PROPERTIES
                FIXTURES_REQUIRED prism_parity_display_color_reader_vulkan)
        endif()
    endif()
    # UsdLuxShapingAPI: point spotlights (cone, softness, focus) and IES
    # profiles over a floor seen from above, checked pixel by pixel against
    # the analytic irradiance (prism_light_shaping_test) in each loader and on
    # Vulkan; every light shape shaped (spotlight_area: parity, CPU/Vulkan,
    # and MIS against BSDF sampling alone).
    set(_prism_shaping_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_shaping_devices vulkan)
    endif()
    foreach(_device IN LISTS _prism_shaping_devices)
        set(_tag "")
        if(_device STREQUAL "vulkan")
            set(_tag _vulkan)
        endif()
        prism_add_parity_fixture(NAME spotlight${_tag} SCENE tests/hydra/fixtures/spotlight.usda
            WIDTH 512 HEIGHT 128 SPP 16 CLI_DEVICE ${_device})
        prism_add_parity_fixture(NAME ies_light${_tag} SCENE tests/hydra/fixtures/ies_light.usda
            WIDTH 512 HEIGHT 128 SPP 16 CLI_DEVICE ${_device})
        prism_add_parity_fixture(NAME spotlight_area${_tag} SCENE tests/hydra/fixtures/spotlight_area.usda
            WIDTH 96 HEIGHT 64 SPP 64 TOLERANCE 0.1 MEAN_TOLERANCE 0.01 CLI_DEVICE ${_device})
        if(TARGET prism_light_shaping_test)
            set(_frontends cli hydra)
            if(_device STREQUAL "vulkan")
                set(_frontends cli)
            endif()
            foreach(_frontend IN LISTS _frontends)
                set(_suffix ${_frontend})
                if(_device STREQUAL "vulkan")
                    set(_suffix vulkan)
                endif()
                add_test(NAME prism_light_shaping_spotlight_${_suffix}
                    COMMAND prism_light_shaping_test spotlight "${prism_parity_spotlight${_tag}_dir}/${_frontend}/image.exr")
                set_tests_properties(prism_light_shaping_spotlight_${_suffix} PROPERTIES
                    FIXTURES_REQUIRED prism_parity_spotlight${_tag})
                add_test(NAME prism_light_shaping_ies_${_suffix}
                    COMMAND prism_light_shaping_test ies "${prism_parity_ies_light${_tag}_dir}/${_frontend}/image.exr"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/ies/cosine_lobe.ies")
                set_tests_properties(prism_light_shaping_ies_${_suffix} PROPERTIES
                    FIXTURES_REQUIRED prism_parity_ies_light${_tag})
            endforeach()
        endif()
    endforeach()
    # Shaped lights stay unbiased under MIS: next-event estimation with MIS and
    # BSDF sampling alone agree (the mean: 0.8% apart at 4096 spp, 0.2% at
    # 32768, as noise; noise in the BSDF-only image).
    foreach(_sampling mis bsdf)
        add_test(NAME prism_light_shaping_area_${_sampling}_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/spotlight_area.usda"
                --camera /World/Camera --width 48 --height 32 --spp 16384 ${_prism_fixed_sampling} --device cpu
                --max-sample-radiance 0 --max-indirect-radiance 0 --environment-sampling ${_sampling}
                --output "${CMAKE_BINARY_DIR}/light_shaping/area_${_sampling}.exr")
        set_tests_properties(prism_light_shaping_area_${_sampling}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
            FIXTURES_SETUP prism_light_shaping_area_sampling)
    endforeach()
    add_test(NAME prism_light_shaping_area_consistency
        COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/light_shaping/area_mis.exr"
            "${CMAKE_BINARY_DIR}/light_shaping/area_bsdf.exr" --tolerance 1 --mean-tolerance 0.01)
    set_tests_properties(prism_light_shaping_area_consistency PROPERTIES
        FIXTURES_REQUIRED prism_light_shaping_area_sampling)
    # Unshaped rect, disk, sphere and cylinder lights against the irradiance
    # integrated over their surfaces, with next-event estimation (MIS; each
    # pixel too) and with BSDF sampling alone (the light around each light in
    # total: a pixel of it is noisy). Both strategies must reach the UsdLux
    # radiance, not merely agree, with the default clamps: direct lighting
    # is not clamped. The same checks on Metal.
    if(TARGET prism_light_shaping_test)
        set(_prism_area_light_devices cpu)
        if(PRISM_ENABLE_METAL)
            list(APPEND _prism_area_light_devices metal)
        endif()
        foreach(_device IN LISTS _prism_area_light_devices)
            set(_suffix "")
            if(NOT _device STREQUAL "cpu")
                set(_suffix "_${_device}")
            endif()
            foreach(_sampling mis bsdf)
                set(_spp 256)
                set(_check 0.005 0.1)
                if(_sampling STREQUAL "bsdf")
                    set(_spp 1024)
                    set(_check 0.015)
                endif()
                set(_name prism_area_lights_${_sampling}${_suffix})
                add_test(NAME ${_name}_render
                    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/area_lights.usda"
                        --camera /World/Camera --width 512 --height 128 --spp ${_spp} ${_prism_fixed_sampling}
                        --device ${_device} --environment-sampling ${_sampling}
                        --output "${CMAKE_BINARY_DIR}/area_lights/${_sampling}${_suffix}.exr")
                set_tests_properties(${_name}_render PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${_device}"
                    FIXTURES_SETUP ${_name})
                add_test(NAME ${_name}
                    COMMAND prism_light_shaping_test area "${CMAKE_BINARY_DIR}/area_lights/${_sampling}${_suffix}.exr"
                        ${_check})
                set_tests_properties(${_name} PROPERTIES FIXTURES_REQUIRED ${_name})
            endforeach()
        endforeach()
    endif()
    # Radiance clamps (docs/hydra_settings.md, "Clamps"). A light of radiance
    # 40 seen by the camera keeps it with the default clamps (CLI and Hydra);
    # the direct clamp and the sample clamp scale it to their limits.
    set(_clamps_dir "${CMAKE_BINARY_DIR}/radiance_clamps")
    set(_visible "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/radiance_clamps_visible.usda")
    foreach(_case "defaults;40;" "direct;20;--max-direct-radiance;20" "sample;10;--max-sample-radiance;10")
        list(GET _case 0 _name)
        list(GET _case 1 _mean)
        list(SUBLIST _case 2 -1 _args)
        add_test(NAME prism_radiance_clamps_visible_${_name}_render
            COMMAND PrismRT --scene "${_visible}" --camera /World/Camera --width 64 --height 64 --spp 4
                ${_prism_fixed_sampling} --device cpu ${_args} --output "${_clamps_dir}/visible_${_name}.exr")
        set_tests_properties(prism_radiance_clamps_visible_${_name}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
            FIXTURES_SETUP prism_radiance_clamps_visible_${_name})
        add_test(NAME prism_radiance_clamps_visible_${_name}
            COMMAND prism_compare_images "${_clamps_dir}/visible_${_name}.exr"
                --expect-mean ${_mean} --mean-tolerance 0.001 --max-deviation 0.001 --crop 20 20 44 44)
        set_tests_properties(prism_radiance_clamps_visible_${_name} PROPERTIES
            FIXTURES_REQUIRED prism_radiance_clamps_visible_${_name})
    endforeach()
    add_test(NAME prism_radiance_clamps_visible_hydra_render
        COMMAND prism_hydra_render "${_visible}" /World/Camera "${_clamps_dir}/visible_hydra.exr" 64 64 4
            ${_prism_fixed_sampling})
    set_tests_properties(prism_radiance_clamps_visible_hydra_render PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
        FIXTURES_SETUP prism_radiance_clamps_visible_hydra)
    add_test(NAME prism_radiance_clamps_visible_hydra
        COMMAND prism_compare_images "${_clamps_dir}/visible_hydra.exr"
            --expect-mean 40 --mean-tolerance 0.001 --max-deviation 0.001 --crop 20 20 44 44)
    set_tests_properties(prism_radiance_clamps_visible_hydra PROPERTIES
        FIXTURES_REQUIRED prism_radiance_clamps_visible_hydra)
    # An indirect firefly: one sample per pixel, each at most two contributions
    # after two scattering events. Unclamped, some pixels are far above 20;
    # with an indirect clamp of 10 none is. The default is unclamped.
    set(_indirect "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/radiance_clamps_indirect.usda")
    foreach(_case "clamped;--max-value;20.001;--max-indirect-radiance;10"
                  "unclamped;--min-peak;40;--max-indirect-radiance;0" "defaults;--min-peak;40;")
        list(GET _case 0 _name)
        list(SUBLIST _case 1 2 _check)
        list(SUBLIST _case 3 -1 _args)
        add_test(NAME prism_radiance_clamps_indirect_${_name}_render
            COMMAND PrismRT --scene "${_indirect}" --camera /World/Camera --width 64 --height 64 --spp 1
                --max-depth 3 ${_prism_fixed_sampling} --device cpu ${_args}
                --output "${_clamps_dir}/indirect_${_name}.exr")
        set_tests_properties(prism_radiance_clamps_indirect_${_name}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
            FIXTURES_SETUP prism_radiance_clamps_indirect_${_name})
        add_test(NAME prism_radiance_clamps_indirect_${_name}
            COMMAND prism_compare_images "${_clamps_dir}/indirect_${_name}.exr"
                --expect-mean 0 --mean-tolerance 1000 ${_check})
        set_tests_properties(prism_radiance_clamps_indirect_${_name} PROPERTIES
            FIXTURES_REQUIRED prism_radiance_clamps_indirect_${_name})
    endforeach()
    # A delta distant light reaches a scattering medium behind an index-matched
    # (IOR 1, smooth, untinted) boundary by next-event estimation through it:
    # the single-scattered radiance seen through the sphere's centre is
    # sigma_s E / (4 pi) times the chord's transmittances, 0.0301 over the
    # central 16 x 16 pixels (multiple scattering adds about 1%). Without the
    # connection the medium is black.
    set(_matched "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/matched_boundary_medium.usda")
    add_test(NAME prism_matched_boundary_medium_render
        COMMAND PrismRT --scene "${_matched}" --camera /World/Camera --width 128 --height 128 --spp 1024
            ${_prism_fixed_sampling} --device cpu --denoise none --default-dome false
            --output "${CMAKE_BINARY_DIR}/matched_boundary/medium.exr")
    set_tests_properties(prism_matched_boundary_medium_render PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
        FIXTURES_SETUP prism_matched_boundary_medium)
    add_test(NAME prism_matched_boundary_medium
        COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/matched_boundary/medium.exr"
            --expect-mean 0.0303 --mean-tolerance 0.0008 --crop 56 56 72 72)
    set_tests_properties(prism_matched_boundary_medium PROPERTIES
        FIXTURES_REQUIRED prism_matched_boundary_medium)
    # A cube of it, without authored normals and with its faces' normals, has
    # the same brightness where the interpolated normal grazes the camera's
    # rays (a vertical line of the left face; 0.0016 when the boundary counts as
    # closed there).
    foreach(_cube cube cube_flat)
        add_test(NAME prism_matched_boundary_${_cube}_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/matched_boundary_${_cube}.usda"
                --camera /World/Camera --width 256 --height 256 --spp 256 ${_prism_fixed_sampling} --device cpu
                --denoise none --default-dome false --output "${CMAKE_BINARY_DIR}/matched_boundary/${_cube}.exr")
        set_tests_properties(prism_matched_boundary_${_cube}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
            FIXTURES_SETUP prism_matched_boundary_${_cube})
        add_test(NAME prism_matched_boundary_${_cube}
            COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/matched_boundary/${_cube}.exr"
                --expect-mean 0.00485 --mean-tolerance 0.0003 --crop 50 75 53 135)
        set_tests_properties(prism_matched_boundary_${_cube} PROPERTIES
            FIXTURES_REQUIRED prism_matched_boundary_${_cube})
    endforeach()
    # Shadow rays through smooth thin glass: a delta light straight down
    # through a thin-walled glass pane lights the floor under it with its
    # transmittance, 0.9605 at normal incidence (the compiled material's BSDF
    # sampled 200000 times there; the dielectric albedo survey of the same
    # OpenPBR inputs gives 0.962). Direct light only (--max-depth 2: the
    # pane's reflection back onto the floor adds about 2% more): 0.159155 x
    # 0.9605 under the pane, 0.159155 without it (thin_glass_shadow_open.usda).
    # A blocked shadow ray left the floor black there. The varying panes
    # (thin_glass_shadow_varying*.usda) transmit everywhere but at the point
    # the material's load-time probes evaluate, or only there: the first
    # must shade the floor as the uniform pane does, the second not at all.
    # With the pane's material normal leaning (thin_glass_shadow_tilted.usda),
    # shadow rays sample the wall under that normal as a path's vertex does:
    # 0.159155 x (1 - F) with F the Fresnel reflectance of IOR 1.5 at the
    # adapted normal (44.7 degrees from the ray), 0.1511.
    set(_prism_thin_shadow_dir "${CMAKE_BINARY_DIR}/thin_glass_shadow")
    set(_prism_thin_shadow_args --camera-position -4,0.5,0 --camera-target 0,0,0 --vfov 30 --width 96 --height 64
        --spp 256 --seed 1 ${_prism_fixed_sampling} --max-depth 2 --denoise none --default-dome false --no-progress)
    set(_prism_thin_shadow_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_thin_shadow_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_thin_shadow_devices metal)
    endif()
    foreach(_device IN LISTS _prism_thin_shadow_devices)
        foreach(_case "glass;thin_glass_shadow;0.15287" "open;thin_glass_shadow_open;0.159155"
                      "varying;thin_glass_shadow_varying;0.15287" "varying_opaque;thin_glass_shadow_varying_opaque;0"
                      "tilted;thin_glass_shadow_tilted;0.1511")
            list(GET _case 0 _name)
            list(GET _case 1 _scene)
            list(GET _case 2 _mean)
            set(_test prism_thin_glass_shadow_${_device}_${_name})
            add_test(NAME ${_test}_render
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_scene}.usda"
                    ${_prism_thin_shadow_args} --device ${_device}
                    --output "${_prism_thin_shadow_dir}/${_device}_${_name}.exr")
            set_tests_properties(${_test}_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_thin_shadow_dir}/cache_${_device}"
                FIXTURES_SETUP ${_test}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
            add_test(NAME ${_test}
                COMMAND prism_compare_images "${_prism_thin_shadow_dir}/${_device}_${_name}.exr"
                    --expect-mean ${_mean} --mean-tolerance 0.0015 --crop 30 30 66 40)
            set_tests_properties(${_test} PROPERTIES FIXTURES_REQUIRED ${_test})
        endforeach()
    endforeach()
    foreach(_device IN LISTS _prism_thin_shadow_devices)
        if(_device STREQUAL "cpu")
            continue()
        endif()
        # The same transmittance on the CPU and each GPU device (the pane's
        # shadow: noise of its sampled transmission, the rest of the floor alike).
        add_test(NAME prism_thin_glass_shadow_${_device}_parity
            COMMAND prism_compare_images "${_prism_thin_shadow_dir}/cpu_glass.exr"
                "${_prism_thin_shadow_dir}/${_device}_glass.exr" --tolerance 0.02 --mean-tolerance 0.002)
        set_tests_properties(prism_thin_glass_shadow_${_device}_parity PROPERTIES
            FIXTURES_REQUIRED "prism_thin_glass_shadow_cpu_glass;prism_thin_glass_shadow_${_device}_glass")
        # The same under the leaning material normal.
        add_test(NAME prism_thin_glass_shadow_${_device}_tilted_parity
            COMMAND prism_compare_images "${_prism_thin_shadow_dir}/cpu_tilted.exr"
                "${_prism_thin_shadow_dir}/${_device}_tilted.exr" --tolerance 0.02 --mean-tolerance 0.002)
        set_tests_properties(prism_thin_glass_shadow_${_device}_tilted_parity PROPERTIES
            FIXTURES_REQUIRED "prism_thin_glass_shadow_cpu_tilted;prism_thin_glass_shadow_${_device}_tilted")
    endforeach()
    # A light straight behind a thin wall is the vertex before's (its shadow
    # ray crosses the wall): the wall's own light sample must not count it
    # again. With all bounces, seed 3 has a floor sample straight up the
    # delta light's direction; the pane's light sample there landed on the
    # peak of its smooth lobe, one sample of about 4e12 in one floor pixel.
    foreach(_device IN LISTS _prism_thin_shadow_devices)
        set(_test prism_thin_glass_shadow_${_device}_peak)
        add_test(NAME ${_test}_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/thin_glass_shadow.usda"
                --camera-position -4,0.5,0 --camera-target 0,0,0 --vfov 30 --width 96 --height 64
                --spp 1024 --seed 3 ${_prism_fixed_sampling} --denoise none --default-dome false --no-progress
                --device ${_device} --output "${_prism_thin_shadow_dir}/${_device}_peak.exr")
        set_tests_properties(${_test}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_thin_shadow_dir}/cache_${_device}"
            FIXTURES_SETUP ${_test}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        add_test(NAME ${_test}
            COMMAND prism_compare_images "${_prism_thin_shadow_dir}/${_device}_peak.exr"
                --expect-mean 0.0976 --mean-tolerance 0.002 --max-value 1)
        set_tests_properties(${_test} PROPERTIES FIXTURES_REQUIRED ${_test})
    endforeach()
    # Back faces of single-sided glass whose transmission weight varies over
    # the surface (varying_glass_culling.usda; prism:geometry:honorDoubleSided
    # on): the load-time probes evaluate it where it is opaque, yet paths
    # inside the cube must leave through its back faces as with uniform
    # glass, on every device.
    set(_prism_varying_culling_dir "${CMAKE_BINARY_DIR}/varying_glass_culling")
    foreach(_device IN LISTS _prism_thin_shadow_devices)
        foreach(_case "varying;varying_glass_culling" "uniform;varying_glass_culling_uniform")
            list(GET _case 0 _name)
            list(GET _case 1 _scene)
            set(_test prism_varying_glass_culling_${_device}_${_name})
            add_test(NAME ${_test}_render
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_scene}.usda"
                    --camera /World/Camera --width 64 --height 64 --spp 64 --seed 1 ${_prism_fixed_sampling}
                    --denoise none --default-dome false --no-progress --device ${_device}
                    --output "${_prism_varying_culling_dir}/${_device}_${_name}.exr")
            set_tests_properties(${_test}_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_varying_culling_dir}/cache_${_device}"
                FIXTURES_SETUP ${_test}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        endforeach()
        add_test(NAME prism_varying_glass_culling_${_device}_match
            COMMAND prism_compare_images "${_prism_varying_culling_dir}/${_device}_uniform.exr"
                "${_prism_varying_culling_dir}/${_device}_varying.exr" --tolerance 0.05 --mean-tolerance 0.002)
        set_tests_properties(prism_varying_glass_culling_${_device}_match PROPERTIES
            FIXTURES_REQUIRED "prism_varying_glass_culling_${_device}_varying;prism_varying_glass_culling_${_device}_uniform")
    endforeach()
    # Shadow rays through cutouts to an emitter seen at grazing angles
    # (cutout_grazing_emitter.usda): a slab of opacity 0 in front of the light
    # must not shadow it, on any device (the ceiling it lights matches the
    # same scene without the slab), and the CPU and GPU devices agree. Segments
    # after a crossing that met the emitter before the shadow ray's end
    # darkened the CPU's image by 7.6% (Vulkan's crossing query skips opaque
    # geometry). Direct light only.
    set(_prism_grazing_dir "${CMAKE_BINARY_DIR}/cutout_grazing_emitter")
    set(_prism_grazing_args --camera /World/Camera --width 160 --height 80 --spp 64 --seed 1 ${_prism_fixed_sampling}
        --max-depth 2 --denoise none --default-dome false --no-progress)
    foreach(_device IN LISTS _prism_thin_shadow_devices)
        foreach(_case "clear;cutout_grazing_emitter" "open;cutout_grazing_emitter_open")
            list(GET _case 0 _name)
            list(GET _case 1 _scene)
            set(_test prism_cutout_grazing_emitter_${_device}_${_name})
            add_test(NAME ${_test}_render
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_scene}.usda"
                    ${_prism_grazing_args} --device ${_device}
                    --output "${_prism_grazing_dir}/${_device}_${_name}.exr")
            set_tests_properties(${_test}_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_grazing_dir}/cache_${_device}"
                FIXTURES_SETUP ${_test}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        endforeach()
        set(_prefix prism_cutout_grazing_emitter_${_device})
        add_test(NAME ${_prefix}_match
            COMMAND prism_compare_images "${_prism_grazing_dir}/${_device}_open.exr"
                "${_prism_grazing_dir}/${_device}_clear.exr" --tolerance 0.001 --mean-tolerance 0.0001)
        set_tests_properties(${_prefix}_match PROPERTIES FIXTURES_REQUIRED "${_prefix}_open;${_prefix}_clear")
        if(NOT _device STREQUAL "cpu")
            add_test(NAME ${_prefix}_parity
                COMMAND prism_compare_images "${_prism_grazing_dir}/cpu_clear.exr"
                    "${_prism_grazing_dir}/${_device}_clear.exr" --tolerance 0.001 --mean-tolerance 0.0001)
            set_tests_properties(${_prefix}_parity PROPERTIES
                FIXTURES_REQUIRED "prism_cutout_grazing_emitter_cpu_clear;${_prefix}_clear")
        endif()
    endforeach()
    # A floor lit by two lights through a canopy of cutout opacity 0 matches the
    # same scene without the canopy, and the devices agree: the first light's
    # shadow ray must not change the floor's BSDF.
    set(_prism_two_lights_dir "${CMAKE_BINARY_DIR}/cutout_two_lights")
    foreach(_device IN LISTS _prism_thin_shadow_devices)
        foreach(_case "clear;cutout_two_lights" "open;cutout_two_lights_open")
            list(GET _case 0 _name)
            list(GET _case 1 _scene)
            set(_test prism_cutout_two_lights_${_device}_${_name})
            add_test(NAME ${_test}_render
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_scene}.usda"
                    ${_prism_grazing_args} --device ${_device}
                    --output "${_prism_two_lights_dir}/${_device}_${_name}.exr")
            set_tests_properties(${_test}_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_two_lights_dir}/cache_${_device}"
                FIXTURES_SETUP ${_test}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        endforeach()
        set(_prefix prism_cutout_two_lights_${_device})
        add_test(NAME ${_prefix}_match
            COMMAND prism_compare_images "${_prism_two_lights_dir}/${_device}_open.exr"
                "${_prism_two_lights_dir}/${_device}_clear.exr" --tolerance 0.001 --mean-tolerance 0.0001)
        set_tests_properties(${_prefix}_match PROPERTIES FIXTURES_REQUIRED "${_prefix}_open;${_prefix}_clear")
        if(NOT _device STREQUAL "cpu")
            add_test(NAME ${_prefix}_parity
                COMMAND prism_compare_images "${_prism_two_lights_dir}/cpu_clear.exr"
                    "${_prism_two_lights_dir}/${_device}_clear.exr" --tolerance 0.001 --mean-tolerance 0.0001)
            set_tests_properties(${_prefix}_parity PROPERTIES
                FIXTURES_REQUIRED "prism_cutout_two_lights_cpu_clear;${_prefix}_clear")
        endif()
    endforeach()
    # A texture seen small shows its mean, also through levels of odd sizes
    # (12 x 24 down to 3 x 6 and 1 x 3). "direct" makes the levels without GPU
    # copies.
    set(_prism_small_texture_dir "${CMAKE_BINARY_DIR}/small_texture")
    foreach(_device IN LISTS _prism_thin_shadow_devices)
        set(_prefix prism_small_texture_${_device})
        foreach(_case "constant;_constant;1" "texture;;1" "direct;;0")
            list(GET _case 0 _name)
            list(GET _case 1 _suffix)
            list(GET _case 2 _copies)
            if(_device STREQUAL "cpu" AND _name STREQUAL "direct")
                continue()
            endif()
            add_test(NAME ${_prefix}_${_name}_render
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/small_texture${_suffix}.usda"
                    --camera /World/Camera --width 64 --height 16 --spp 256 --seed 1 ${_prism_fixed_sampling}
                    --default-dome false --no-progress --device ${_device}
                    --output "${_prism_small_texture_dir}/${_device}_${_name}.exr")
            set_tests_properties(${_prefix}_${_name}_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_small_texture_dir}/cache_${_device};PRISM_GPU_TEXTURE_COPIES=${_copies}"
                FIXTURES_SETUP ${_prefix}_${_name}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
            if(NOT _name STREQUAL "constant")
                add_test(NAME ${_prefix}_${_name}_match
                    COMMAND prism_compare_images "${_prism_small_texture_dir}/${_device}_constant.exr"
                        "${_prism_small_texture_dir}/${_device}_${_name}.exr" --tolerance 0.1 --mean-tolerance 0.005)
                set_tests_properties(${_prefix}_${_name}_match PROPERTIES
                    FIXTURES_REQUIRED "${_prefix}_constant;${_prefix}_${_name}")
            endif()
        endforeach()
        if(NOT _device STREQUAL "cpu")
            add_test(NAME ${_prefix}_parity
                COMMAND prism_compare_images "${_prism_small_texture_dir}/cpu_texture.exr"
                    "${_prism_small_texture_dir}/${_device}_texture.exr" --tolerance 0.1 --mean-tolerance 0.005)
            set_tests_properties(${_prefix}_parity PROPERTIES
                FIXTURES_REQUIRED "prism_small_texture_cpu_texture;${_prefix}_texture")
        endif()
    endforeach()
    # Leaves smaller than a pixel, cut close around the opaque part of their
    # texture, block as much light as the area they cover, also in shadows.
    set(_prism_leaves_dir "${CMAKE_BINARY_DIR}/cutout_leaves")
    foreach(_device IN LISTS _prism_thin_shadow_devices)
        set(_prefix prism_cutout_leaves_${_device})
        foreach(_case "constant;_constant" "texture;")
            list(GET _case 0 _name)
            list(GET _case 1 _suffix)
            add_test(NAME ${_prefix}_${_name}_render
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/cutout_leaves${_suffix}.usda"
                    --camera /World/Camera --width 16 --height 4 --spp 4096 --seed 1 ${_prism_fixed_sampling}
                    --default-dome false --no-progress --device ${_device}
                    --output "${_prism_leaves_dir}/${_device}_${_name}.exr")
            set_tests_properties(${_prefix}_${_name}_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_leaves_dir}/cache_${_device}"
                FIXTURES_SETUP ${_prefix}_${_name}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        endforeach()
        add_test(NAME ${_prefix}_match
            COMMAND prism_compare_images "${_prism_leaves_dir}/${_device}_constant.exr"
                "${_prism_leaves_dir}/${_device}_texture.exr" --tolerance 0.05 --mean-tolerance 0.005)
        set_tests_properties(${_prefix}_match PROPERTIES
            FIXTURES_REQUIRED "${_prefix}_constant;${_prefix}_texture")
        if(NOT _device STREQUAL "cpu")
            add_test(NAME ${_prefix}_parity
                COMMAND prism_compare_images "${_prism_leaves_dir}/cpu_texture.exr"
                    "${_prism_leaves_dir}/${_device}_texture.exr" --tolerance 0.05 --mean-tolerance 0.005)
            set_tests_properties(${_prefix}_parity PROPERTIES
                FIXTURES_REQUIRED "prism_cutout_leaves_cpu_texture;${_prefix}_texture")
        endif()
    endforeach()
    # Textures whose alpha is the cutout, from each kind of scene: the colour of
    # the texels that the material cuts out is not seen in small leaves.
    if(TARGET prism_hydra_render AND Python3_EXECUTABLE)
        foreach(_device IN LISTS _prism_thin_shadow_devices)
            foreach(_route usd mtlx gltf obj udim)
                set(_test prism_cutout_colors_${_device}_${_route})
                set(_dir "${CMAKE_BINARY_DIR}/cutout_colors/${_device}_${_route}")
                set(_hydra "")
                if(_route MATCHES "^(usd|udim)$")
                    set(_hydra --hydra $<TARGET_FILE:prism_hydra_render>)
                endif()
                add_test(NAME ${_test}
                    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/materials/cutout_texture_routes.py"
                        ${_route} --renderer $<TARGET_FILE:PrismRT> --compare $<TARGET_FILE:prism_compare_images>
                        --device ${_device} --work "${_dir}/work" ${_hydra})
                set_tests_properties(${_test} PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${_device};PRISM_CACHE_DIR=${_dir}/cache")
            endforeach()
        endforeach()
    endif()
    # Manifold next-event estimation (shaders/integrator/mnee.h): a sphere
    # light inside a glass globe (two refractions) and inside a solid glass
    # ball (one), and a textured emissive sphere (varying emission through a
    # diffuse EDF) inside the globe, over a diffuse floor. The floor's mean is that of the path
    # tracer alone at 16384 samples (two seeds agree within 0.05%), which MNEE
    # reaches at 64 samples. Unclamped, since the path tracer's light behind
    # glass is indirect light. Vulkan matches the CPU in both layouts (the
    # compute kernel and material callables) against the noise floor. The
    # textured sphere's filtered lookups differ between the devices (the
    # CPU's anisotropic mip filter against the GPU sampler's, over the wide
    # footprints of light samples: plain next-event estimation of a textured
    # light differs alike; NRMSE 0.090, the bound a fifth more), so per pixel
    # it is compared loosely, and once
    # more without mip filtering (--texture-filtering bilinear), where the
    # devices agree to the noise floor.
    # Metal runs both layouts too, and renders each scene a second time, which
    # must be bit-identical (_repeat): kernels from unoptimized DXIL rendered
    # these scenes differently from run to run (hlsl_compiler.cpp).
    set(_prism_mnee_dir "${CMAKE_BINARY_DIR}/mnee")
    set(_prism_mnee_args --camera /World/Camera --width 160 --height 120 --spp 64 --seed 1 ${_prism_fixed_sampling}
        --max-indirect-radiance 0 --mnee on --denoise none --default-dome false --no-progress)
    set(_prism_mnee_runs cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_mnee_runs vulkan_kernel vulkan_callables)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_mnee_runs metal_kernel metal_callables)
    endif()
    foreach(_run IN LISTS _prism_mnee_runs)
        set(_device ${_run})
        set(_env "")
        if(_run STREQUAL "vulkan_kernel")
            set(_device vulkan)
            set(_env "PRISM_VULKAN_CALLABLES=0")
        elseif(_run STREQUAL "vulkan_callables")
            set(_device vulkan)
            set(_env "PRISM_VULKAN_CALLABLES=1")
        elseif(_run STREQUAL "metal_kernel")
            set(_device metal)
            set(_env "PRISM_METAL_CALLABLES=0")
        elseif(_run STREQUAL "metal_callables")
            set(_device metal)
            set(_env "PRISM_METAL_CALLABLES=1")
        endif()
        foreach(_case "globe;0.4098;0.02;0.05" "ball;0.9223;0.03;0.05" "textured_bulb;0.1078;0.008;0.11")
            list(GET _case 0 _name)
            list(GET _case 1 _mean)
            list(GET _case 2 _tolerance)
            list(GET _case 3 _parity)
            set(_test prism_mnee_${_name}_${_run})
            add_test(NAME ${_test}_render
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/mnee_${_name}.usda"
                    ${_prism_mnee_args} --device ${_device} --output "${_prism_mnee_dir}/${_run}_${_name}.exr")
            set_tests_properties(${_test}_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_mnee_dir}/cache_${_run};${_env}"
                FIXTURES_SETUP ${_test}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
            add_test(NAME ${_test}
                COMMAND prism_compare_images "${_prism_mnee_dir}/${_run}_${_name}.exr"
                    --expect-mean ${_mean} --mean-tolerance ${_tolerance} --crop 20 70 140 110)
            set_tests_properties(${_test} PROPERTIES FIXTURES_REQUIRED ${_test})
            if(NOT _run STREQUAL "cpu")
                add_test(NAME ${_test}_parity
                    COMMAND prism_compare_images "${_prism_mnee_dir}/cpu_${_name}.exr"
                        "${_prism_mnee_dir}/${_run}_${_name}.exr" --tolerance ${_parity} --mean-tolerance 0.02)
                set_tests_properties(${_test}_parity PROPERTIES
                    FIXTURES_REQUIRED "prism_mnee_${_name}_cpu;${_test}")
            endif()
            if(_device STREQUAL "metal")
                add_test(NAME ${_test}_repeat_render
                    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/mnee_${_name}.usda"
                        ${_prism_mnee_args} --device ${_device}
                        --output "${_prism_mnee_dir}/${_run}_${_name}_repeat.exr")
                set_tests_properties(${_test}_repeat_render PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_mnee_dir}/cache_${_run};${_env}"
                    FIXTURES_REQUIRED ${_test} FIXTURES_SETUP ${_test}_repeat
                    FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
                add_test(NAME ${_test}_repeat
                    COMMAND prism_compare_images "${_prism_mnee_dir}/${_run}_${_name}.exr"
                        "${_prism_mnee_dir}/${_run}_${_name}_repeat.exr" --exact)
                set_tests_properties(${_test}_repeat PROPERTIES FIXTURES_REQUIRED "${_test};${_test}_repeat")
            endif()
        endforeach()
        # Motion blur: the caustic of a near-point bulb through a glass ball
        # that tumbles about its centre while the shutter is open is the still
        # ball's (manifold NEE solves on the ball where each path's time puts
        # it; with the still ball's surface instead, the caustic goes missing:
        # NRMSE 0.65-0.70, mean 3.4-3.8% low; with it, 0.09-0.22 and under
        # 0.4% on every device and seed).
        # The path tracer seldom reaches the bulb through the ball along a
        # chain manifold NEE does not return, with or without motion blur;
        # such a sample keeps its whole weight, thousands of times a caustic
        # sample, and one in a render decides both bounds whatever the device.
        # Indirect light is clamped at 300, which only such samples reach (at
        # most two pixels an image), so manifold NEE's samples stay whole.
        set(_prism_tumbling_args ${_prism_mnee_args})
        list(FIND _prism_tumbling_args --max-indirect-radiance _clamp)
        math(EXPR _clamp "${_clamp} + 1")
        list(REMOVE_AT _prism_tumbling_args ${_clamp})
        list(INSERT _prism_tumbling_args ${_clamp} 300)
        set(_test prism_mnee_tumbling_${_run})
        foreach(_blur true false)
            add_test(NAME ${_test}_render_${_blur}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/mnee_tumbling.usda"
                    ${_prism_tumbling_args} --time 0 --motion-blur ${_blur} --device ${_device}
                    --output "${_prism_mnee_dir}/${_run}_tumbling_${_blur}.exr")
            set_tests_properties(${_test}_render_${_blur} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_mnee_dir}/cache_${_run};${_env}"
                FIXTURES_SETUP ${_test}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        endforeach()
        add_test(NAME ${_test}
            COMMAND prism_compare_images "${_prism_mnee_dir}/${_run}_tumbling_false.exr"
                "${_prism_mnee_dir}/${_run}_tumbling_true.exr" --tolerance 0.35 --mean-tolerance 0.01)
        set_tests_properties(${_test} PROPERTIES FIXTURES_REQUIRED ${_test})
        set(_test prism_mnee_textured_bulb_bilinear_${_run})
        add_test(NAME ${_test}_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/mnee_textured_bulb.usda"
                ${_prism_mnee_args} --texture-filtering bilinear --device ${_device}
                --output "${_prism_mnee_dir}/${_run}_textured_bulb_bilinear.exr")
        set_tests_properties(${_test}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_mnee_dir}/cache_${_run};${_env}"
            FIXTURES_SETUP ${_test}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        if(NOT _run STREQUAL "cpu")
            add_test(NAME ${_test}_parity
                COMMAND prism_compare_images "${_prism_mnee_dir}/cpu_textured_bulb_bilinear.exr"
                    "${_prism_mnee_dir}/${_run}_textured_bulb_bilinear.exr" --tolerance 0.005 --mean-tolerance 0.002)
            set_tests_properties(${_test}_parity PROPERTIES
                FIXTURES_REQUIRED "prism_mnee_textured_bulb_bilinear_cpu;${_test}")
            # The CPU's filter in software (--gpu-texture-filter reference):
            # the filtered lookups agree with the CPU's, and the image to the
            # noise of the two devices' paths (NRMSE 0.0008, as without mip
            # filtering above; the bounds leave twice that). A device that
            # rounds differently can lose or gain one of the manifold walk's
            # rare, bright paths, a single pixel that would dominate the
            # error: the few pixels that differ most are left out
            # (--outliers). The hardware filter still fails these bounds by an
            # order of magnitude.
            set(_test prism_mnee_textured_bulb_reference_${_run})
            add_test(NAME ${_test}_render
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/mnee_textured_bulb.usda"
                    ${_prism_mnee_args} --gpu-texture-filter reference --device ${_device}
                    --output "${_prism_mnee_dir}/${_run}_textured_bulb_reference.exr")
            set_tests_properties(${_test}_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_mnee_dir}/cache_${_run};${_env}"
                FIXTURES_SETUP ${_test}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
            add_test(NAME ${_test}_parity
                COMMAND prism_compare_images "${_prism_mnee_dir}/cpu_textured_bulb.exr"
                    "${_prism_mnee_dir}/${_run}_textured_bulb_reference.exr" --tolerance 0.0015 --mean-tolerance 0.0005
                    --outliers 4)
            set_tests_properties(${_test}_parity PROPERTIES
                FIXTURES_REQUIRED "prism_mnee_textured_bulb_cpu;${_test}")
            # The same bounds reject the hardware filter's image (the render
            # above without --gpu-texture-filter reference).
            add_test(NAME prism_mnee_textured_bulb_hardware_rejected_${_run}
                COMMAND ${CMAKE_COMMAND} -DCOMPARE=$<TARGET_FILE:prism_compare_images>
                    -DREFERENCE=${_prism_mnee_dir}/cpu_textured_bulb.exr
                    -DACTUAL=${_prism_mnee_dir}/${_run}_textured_bulb.exr -DTOLERANCE=0.0015
                    "-DARGS=--mean-tolerance|0.0005|--outliers|4"
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/expect_compare_failure.cmake)
            set_tests_properties(prism_mnee_textured_bulb_hardware_rejected_${_run} PROPERTIES
                FIXTURES_REQUIRED "prism_mnee_textured_bulb_cpu;prism_mnee_textured_bulb_${_run}")
        endif()
    endforeach()
    # The setting reaches the integrator through both loaders alike.
    prism_add_parity_fixture(NAME mnee_globe SCENE tests/hydra/fixtures/mnee_globe.usda
        WIDTH 96 HEIGHT 72 SPP 16 TOLERANCE 0.05 MEAN_TOLERANCE 0.02 ARGS --mnee on
        CLI_ARGS --max-indirect-radiance 0 HYDRA_ARGS --indirect-clamp 0)
    # The caustic pass (prism:paths:causticPass): the CLI's light paths per
    # round of samples and Hydra's per pass weigh against the path tracer
    # alike; as a flag and on the RenderSettings prim.
    prism_add_parity_fixture(NAME caustic_mirror SCENE tests/hydra/fixtures/caustic_mirror.usda
        WIDTH 64 HEIGHT 64 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 ARGS --caustic-pass on
        CLI_ARGS --max-indirect-radiance 0 HYDRA_ARGS --indirect-clamp 0)
    prism_add_parity_fixture(NAME caustic_bathroom SCENE tests/hydra/fixtures/caustic_bathroom.usda
        WIDTH 64 HEIGHT 64 SPP 64 TOLERANCE 0.1 MEAN_TOLERANCE 0.02 ARGS --caustic-pass on
        CLI_ARGS --max-indirect-radiance 0 HYDRA_ARGS --indirect-clamp 0)
    prism_add_parity_fixture(NAME caustic_mirror_settings SCENE tests/hydra/fixtures/caustic_mirror_settings.usda
        WIDTH 64 HEIGHT 64 SPP 64 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 ARGS --render-settings /Render/Settings
        CLI_ARGS --max-indirect-radiance 0 HYDRA_ARGS --indirect-clamp 0)
    # Denoising reads only the albedo and normal of the light AOVs, which the
    # caustic pass leaves alone: with it, both loaders' colour beside the
    # denoised layer is the colour of the same render without denoising (the
    # delegate rendered without the caustic pass while it denoised).
    if(PRISM_ENABLE_OIDN)
        set(_prism_caustic_denoise_dir "${CMAKE_BINARY_DIR}/caustic_denoise")
        set(_prism_caustic_denoise_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/caustic_mirror.usda")
        foreach(_denoise none aov)
            add_test(NAME prism_caustic_denoise_${_denoise}_cli
                COMMAND PrismRT --scene "${_prism_caustic_denoise_scene}" --camera /World/Camera --width 64
                    --height 64 --spp 16 --seed 1 ${_prism_fixed_sampling} --caustic-pass on
                    --max-indirect-radiance 0 --denoise ${_denoise} --device cpu --no-progress
                    --output "${_prism_caustic_denoise_dir}/cli_${_denoise}.exr")
            add_test(NAME prism_caustic_denoise_${_denoise}_hydra
                COMMAND prism_hydra_render "${_prism_caustic_denoise_scene}" /World/Camera
                    "${_prism_caustic_denoise_dir}/hydra_${_denoise}.exr" 64 64 16 ${_prism_fixed_sampling}
                    --seed 1 --caustic-pass on --indirect-clamp 0 --denoise ${_denoise})
            foreach(_frontend cli hydra)
                set_tests_properties(prism_caustic_denoise_${_denoise}_${_frontend} PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                    FIXTURES_SETUP prism_caustic_denoise_${_frontend})
            endforeach()
        endforeach()
        foreach(_frontend cli hydra)
            add_test(NAME prism_caustic_denoise_${_frontend}
                COMMAND prism_compare_images "${_prism_caustic_denoise_dir}/${_frontend}_none.exr"
                    "${_prism_caustic_denoise_dir}/${_frontend}_aov.exr" --exact)
            set_tests_properties(prism_caustic_denoise_${_frontend} PROPERTIES
                FIXTURES_REQUIRED prism_caustic_denoise_${_frontend})
        endforeach()
    endif()
    # The caustic pass seen by a camera under a scaled and sheared parent
    # (caustic_mirror_scaled_camera.usda) renders the path tracer's image
    # alone, to the noise floor of two seeds of the latter, where the caustic
    # lies (the bottom quarter): weighing the camera's pixels per solid angle
    # in camera space made it a quarter too bright there; seeds of the path
    # tracer differ by up to 4%.
    set(_prism_caustic_dir "${CMAKE_BINARY_DIR}/caustic_cpu")
    set(_prism_caustic_args --width 96 --height 96 --spp 1024 ${_prism_fixed_sampling} --max-indirect-radiance 0
        --denoise none --no-progress --device cpu)
    foreach(_render "on_1;on;1" "off_1;off;1" "off_2;off;2")
        list(GET _render 0 _name)
        list(GET _render 1 _mode)
        list(GET _render 2 _seed)
        add_test(NAME prism_caustic_scaled_camera_render_${_name}
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/caustic_mirror_scaled_camera.usda"
                --camera /World/Rig/Camera ${_prism_caustic_args} --seed ${_seed} --caustic-pass ${_mode}
                --output "${_prism_caustic_dir}/scaled_camera_${_name}.exr")
        set_tests_properties(prism_caustic_scaled_camera_render_${_name} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_caustic_dir}/cache"
            FIXTURES_SETUP prism_caustic_scaled_camera
            FAIL_REGULAR_EXPRESSION "magenta error material")
    endforeach()
    add_test(NAME prism_caustic_scaled_camera
        COMMAND prism_compare_images "${_prism_caustic_dir}/scaled_camera_off_1.exr"
            "${_prism_caustic_dir}/scaled_camera_on_1.exr" --floor "${_prism_caustic_dir}/scaled_camera_off_2.exr" 1.0
            --mean-tolerance 0.06 --crop 0 72 96 96)
    set_tests_properties(prism_caustic_scaled_camera PROPERTIES FIXTURES_REQUIRED prism_caustic_scaled_camera)
    # The sample clamp (--max-sample-radiance) limits the light paths' estimate
    # of a pixel per sample index as it limits the path tracer's sample, so no
    # pixel exceeds twice the clamp.
    add_test(NAME prism_caustic_sample_clamp_render
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/caustic_mirror.usda"
            --camera /World/Camera --width 64 --height 64 --spp 4 --seed 1 ${_prism_fixed_sampling}
            --max-sample-radiance 0.05 --max-indirect-radiance 0 --denoise none --no-progress --device cpu
            --caustic-pass on --output "${_prism_caustic_dir}/sample_clamp.exr")
    set_tests_properties(prism_caustic_sample_clamp_render PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_caustic_dir}/cache"
        FIXTURES_SETUP prism_caustic_sample_clamp
        FAIL_REGULAR_EXPRESSION "magenta error material")
    add_test(NAME prism_caustic_sample_clamp
        COMMAND prism_compare_images "${_prism_caustic_dir}/sample_clamp.exr" --expect-mean 0 --mean-tolerance 1
            --max-value 0.1001)
    set_tests_properties(prism_caustic_sample_clamp PROPERTIES FIXTURES_REQUIRED prism_caustic_sample_clamp)
    # A scene whose only glass is dispersive renders without the caustic pass
    # (light paths do not follow dispersion): on says so in both loaders,
    # and the render equals the one with the pass off.
    set(_prism_caustic_dispersive "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/caustic_dispersive.usda")
    set(_prism_caustic_dispersive_warning
        "caustic pass is on but not used: no material is a smooth mirror or smooth glass; dispersive glass")
    foreach(_mode on off)
        add_test(NAME prism_caustic_dispersive_render_${_mode}
            COMMAND PrismRT --scene "${_prism_caustic_dispersive}" --camera /World/Camera --width 48 --height 48
                --spp 4 --seed 1 ${_prism_fixed_sampling} --denoise none --no-progress --device cpu
                --caustic-pass ${_mode} --output "${_prism_caustic_dir}/dispersive_${_mode}.exr")
        set_tests_properties(prism_caustic_dispersive_render_${_mode} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_caustic_dir}/cache"
            FIXTURES_SETUP prism_caustic_dispersive)
    endforeach()
    set_tests_properties(prism_caustic_dispersive_render_on PROPERTIES
        PASS_REGULAR_EXPRESSION "${_prism_caustic_dispersive_warning}")
    set_tests_properties(prism_caustic_dispersive_render_off PROPERTIES
        FAIL_REGULAR_EXPRESSION "caustic pass is on but not used|magenta error material")
    add_test(NAME prism_caustic_dispersive
        COMMAND prism_compare_images "${_prism_caustic_dir}/dispersive_off.exr"
            "${_prism_caustic_dir}/dispersive_on.exr" --exact)
    set_tests_properties(prism_caustic_dispersive PROPERTIES FIXTURES_REQUIRED prism_caustic_dispersive)
    add_test(NAME prism_caustic_dispersive_hydra
        COMMAND prism_hydra_render "${_prism_caustic_dispersive}" /World/Camera
            "${_prism_caustic_dir}/dispersive_hydra.exr" 48 48 4 ${_prism_fixed_sampling} --seed 1
            --caustic-pass on)
    set_tests_properties(prism_caustic_dispersive_hydra PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu;PRISM_CACHE_DIR=${_prism_caustic_dir}/cache_hydra"
        PASS_REGULAR_EXPRESSION "${_prism_caustic_dispersive_warning}")
    # Straight thin-wall crossings keep the medium (thin_glass_medium.usda):
    # through an absorbing box of transmittance 0.25 the backdrop (1) is
    # 0.249, times the pane's 0.96 for each pane crossed (inner pane right,
    # outer pane top). Leaving the box's medium at the inner pane made the
    # right half twice as bright.
    set(_prism_thin_medium "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/thin_glass_medium.usda")
    foreach(_device IN LISTS _prism_thin_shadow_devices)
        set(_test prism_thin_glass_medium_${_device})
        add_test(NAME ${_test}_render
            COMMAND PrismRT --scene "${_prism_thin_medium}" --camera /World/Camera --width 128 --height 128
                --spp 64 --seed 1 ${_prism_fixed_sampling} --denoise none --default-dome false --no-progress
                --device ${_device} --output "${_prism_thin_shadow_dir}/medium_${_device}.exr")
        set_tests_properties(${_test}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_thin_shadow_dir}/cache_${_device}"
            FIXTURES_SETUP ${_test}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        foreach(_case "bottom_left;20 74 54 108;0.2490" "bottom_right;74 74 108 108;0.2390"
                      "top_left;20 20 54 54;0.2391" "top_right;74 20 108 54;0.2296")
            list(GET _case 0 _name)
            list(GET _case 1 _crop)
            list(GET _case 2 _mean)
            separate_arguments(_crop)
            add_test(NAME ${_test}_${_name}
                COMMAND prism_compare_images "${_prism_thin_shadow_dir}/medium_${_device}.exr"
                    --expect-mean ${_mean} --mean-tolerance 0.003 --crop ${_crop})
            set_tests_properties(${_test}_${_name} PROPERTIES FIXTURES_REQUIRED ${_test})
        endforeach()
    endforeach()
    foreach(_device IN LISTS _prism_thin_shadow_devices)
        if(_device STREQUAL "cpu")
            continue()
        endif()
        add_test(NAME prism_thin_glass_medium_${_device}_parity
            COMMAND prism_compare_images "${_prism_thin_shadow_dir}/medium_cpu.exr"
                "${_prism_thin_shadow_dir}/medium_${_device}.exr" --tolerance 0.02 --mean-tolerance 0.002)
        set_tests_properties(prism_thin_glass_medium_${_device}_parity PROPERTIES
            FIXTURES_REQUIRED "prism_thin_glass_medium_cpu;prism_thin_glass_medium_${_device}")
    endforeach()
    # A delta light reaches a scattering medium through a smooth thin pane
    # and an index-matched boundary (thin_glass_matched_medium.usda): next-event
    # estimation from the medium crosses both, so the centre is
    # prism_matched_boundary_medium's 0.0303 times the pane's 0.9605.
    foreach(_device IN LISTS _prism_thin_shadow_devices)
        set(_test prism_thin_glass_matched_medium_${_device})
        add_test(NAME ${_test}_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/thin_glass_matched_medium.usda"
                --camera /World/Camera --width 128 --height 128 --spp 1024 ${_prism_fixed_sampling} --device ${_device}
                --denoise none --default-dome false --no-progress
                --output "${_prism_thin_shadow_dir}/matched_medium_${_device}.exr")
        set_tests_properties(${_test}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_thin_shadow_dir}/cache_${_device}"
            FIXTURES_SETUP ${_test}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        add_test(NAME ${_test}
            COMMAND prism_compare_images "${_prism_thin_shadow_dir}/matched_medium_${_device}.exr"
                --expect-mean 0.0291 --mean-tolerance 0.0008 --crop 56 56 72 72)
        set_tests_properties(${_test} PROPERTIES FIXTURES_REQUIRED ${_test})
    endforeach()
    foreach(_device IN LISTS _prism_thin_shadow_devices)
        if(_device STREQUAL "cpu")
            continue()
        endif()
        # The devices' medium walks round differently: 0.027 normalized RMSE at
        # 256 samples, against 0.48 between two seeds of the CPU.
        add_test(NAME prism_thin_glass_matched_medium_${_device}_parity
            COMMAND prism_compare_images "${_prism_thin_shadow_dir}/matched_medium_cpu.exr"
                "${_prism_thin_shadow_dir}/matched_medium_${_device}.exr" --tolerance 0.05 --mean-tolerance 0.005)
        set_tests_properties(prism_thin_glass_matched_medium_${_device}_parity PROPERTIES
            FIXTURES_REQUIRED "prism_thin_glass_matched_medium_cpu;prism_thin_glass_matched_medium_${_device}")
    endforeach()
    # Light AOVs with all three clamps low: each contribution is clamped
    # before it is split, so diffuse + specular + emission is still the colour.
    prism_add_parity_fixture(NAME light_aovs_clamped SCENE tests/hydra/fixtures/light_aovs.usda
        PRODUCTS light_aovs.exr
        CLI_ARGS --max-indirect-radiance 0.2 --max-direct-radiance 1 --max-sample-radiance 2
        HYDRA_ARGS --indirect-clamp 0.2 --direct-clamp 1 --sample-clamp 2
        LAYERS light_aovs.exr:Diffuse light_aovs.exr:Specular light_aovs.exr:Emission)
    if(TARGET prism_scene_features_test)
        foreach(_frontend cli hydra)
            add_test(NAME prism_scene_features_light_aovs_clamped_${_frontend}
                COMMAND prism_scene_features_test light_aovs_sum
                    "${prism_parity_light_aovs_clamped_dir}/${_frontend}/light_aovs.exr")
            set_tests_properties(prism_scene_features_light_aovs_clamped_${_frontend} PROPERTIES
                FIXTURES_REQUIRED prism_parity_light_aovs_clamped)
        endforeach()
    endif()
    # Light inputs:diffuse / inputs:specular: the full image and its
    # diffuse-only and specular-only variants. As for "lights", the loaders
    # order the lights differently: noise, not bias (the mean agrees).
    foreach(_variant light_lobes light_lobes_diffuse light_lobes_specular)
        prism_add_parity_fixture(NAME ${_variant} SCENE tests/hydra/fixtures/${_variant}.usda SPP 64
            TOLERANCE 0.05 MEAN_TOLERANCE 0.01)
    endforeach()
    if(TARGET prism_scene_features_test)
        foreach(_frontend cli hydra)
            add_test(NAME prism_scene_features_light_lobes_${_frontend}
                COMMAND prism_scene_features_test light_lobes
                    "${prism_parity_light_lobes_dir}/${_frontend}/image.exr"
                    "${prism_parity_light_lobes_diffuse_dir}/${_frontend}/image.exr"
                    "${prism_parity_light_lobes_specular_dir}/${_frontend}/image.exr")
            set_tests_properties(prism_scene_features_light_lobes_${_frontend} PROPERTIES
                FIXTURES_REQUIRED "prism_parity_light_lobes;prism_parity_light_lobes_diffuse;prism_parity_light_lobes_specular")
        endforeach()
        # Each lobe is unbiased: next-event estimation (which splits the BSDF
        # evaluation) and BSDF sampling alone (which scales light hits by the
        # sample's diffuse fraction) agree. No sample clamp: it would bias the
        # BSDF-only render.
        foreach(_variant light_lobes_diffuse light_lobes_specular)
            foreach(_sampling mis bsdf)
                add_test(NAME prism_scene_features_${_variant}_${_sampling}_render
                    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_variant}.usda"
                        --camera /World/Camera --width 32 --height 32 --spp 1024 ${_prism_fixed_sampling} --device cpu
                        --max-sample-radiance 0 --max-indirect-radiance 0 --environment-sampling ${_sampling}
                        --output "${CMAKE_BINARY_DIR}/scene_features/${_variant}_${_sampling}.exr")
                set_tests_properties(prism_scene_features_${_variant}_${_sampling}_render PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                    FIXTURES_SETUP prism_scene_features_${_variant}_sampling)
            endforeach()
            add_test(NAME prism_scene_features_${_variant}_consistency
                COMMAND prism_scene_features_test lobes_consistency
                    "${CMAKE_BINARY_DIR}/scene_features/${_variant}_mis.exr"
                    "${CMAKE_BINARY_DIR}/scene_features/${_variant}_bsdf.exr")
            set_tests_properties(prism_scene_features_${_variant}_consistency PROPERTIES
                FIXTURES_REQUIRED prism_scene_features_${_variant}_sampling)
        endforeach()
        # Delta paths (smooth glass, null crossings) are never MIS weighted:
        # with environment sampling on or off the furnace renders the same.
        foreach(_sampling mis bsdf)
            add_test(NAME prism_scene_features_glass_furnace_${_sampling}_render
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/glass_furnace.usda"
                    --camera /World/Camera --width 64 --height 64 --spp 64 ${_prism_fixed_sampling} --device cpu
                    --environment-sampling ${_sampling}
                    --output "${CMAKE_BINARY_DIR}/scene_features/glass_furnace_${_sampling}.exr")
            set_tests_properties(prism_scene_features_glass_furnace_${_sampling}_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                FIXTURES_SETUP prism_scene_features_glass_furnace_sampling)
        endforeach()
        add_test(NAME prism_scene_features_glass_furnace_sampling
            COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/scene_features/glass_furnace_bsdf.exr"
                "${CMAKE_BINARY_DIR}/scene_features/glass_furnace_mis.exr" --tolerance 0.005 --mean-tolerance 0.001
                --allow-flat)
        set_tests_properties(prism_scene_features_glass_furnace_sampling PROPERTIES
            FIXTURES_REQUIRED prism_scene_features_glass_furnace_sampling)
        # The hair BSDF's evaluation and pdf agree with its sampling: the dome
        # lights the fibres alike through BSDF samples alone and with MIS.
        foreach(_sampling mis bsdf)
            add_test(NAME prism_scene_features_curves_hair_${_sampling}_render
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/curves_hair.usda"
                    --camera /World/Camera --width 64 --height 64 --spp 256 ${_prism_fixed_sampling} --device cpu
                    --environment-sampling ${_sampling}
                    --output "${CMAKE_BINARY_DIR}/scene_features/curves_hair_${_sampling}.exr")
            set_tests_properties(prism_scene_features_curves_hair_${_sampling}_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                FIXTURES_SETUP prism_scene_features_curves_hair_sampling)
        endforeach()
        add_test(NAME prism_scene_features_curves_hair_sampling
            COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/scene_features/curves_hair_bsdf.exr"
                "${CMAKE_BINARY_DIR}/scene_features/curves_hair_mis.exr" --tolerance 0.05 --mean-tolerance 0.01)
        set_tests_properties(prism_scene_features_curves_hair_sampling PROPERTIES
            FIXTURES_REQUIRED prism_scene_features_curves_hair_sampling)
        # Rough thin walls conserve energy: the thin-walled glass sphere of
        # roughness 0.5 renders the dome with BSDF sampling alone.
        add_test(NAME prism_scene_features_thin_glass_furnace_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/thin_glass_furnace.usda"
                --camera /World/Camera --width 64 --height 64 --spp 64 ${_prism_fixed_sampling} --device cpu
                --environment-sampling bsdf
                --output "${CMAKE_BINARY_DIR}/scene_features/thin_glass_furnace_bsdf.exr")
        set_tests_properties(prism_scene_features_thin_glass_furnace_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
            FIXTURES_SETUP prism_scene_features_thin_glass_furnace)
        add_test(NAME prism_scene_features_thin_glass_furnace
            COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/scene_features/thin_glass_furnace_bsdf.exr"
                --expect-mean 1 --mean-tolerance 0.005)
        set_tests_properties(prism_scene_features_thin_glass_furnace PROPERTIES
            FIXTURES_REQUIRED prism_scene_features_thin_glass_furnace)
        # Normal maps near silhouettes: the renderer adapts a mapped normal that
        # faces away from the viewer (MDL's adapt_normal hook), so no pixel of
        # the white-dome scene is dark; the mild map seen head-on (the middle
        # sphere's centre) needs no adaptation and keeps its brightness.
        add_test(NAME prism_scene_features_normal_map_silhouette_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/normal_map_silhouette.usda"
                --camera /World/Camera --width 640 --height 256 --spp 32 ${_prism_fixed_sampling} --device cpu
                --output "${CMAKE_BINARY_DIR}/scene_features/normal_map_silhouette.exr")
        set_tests_properties(prism_scene_features_normal_map_silhouette_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
            FIXTURES_SETUP prism_scene_features_normal_map_silhouette)
        add_test(NAME prism_scene_features_normal_map_silhouette_dark
            COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/scene_features/normal_map_silhouette.exr"
                --expect-mean 0 --mean-tolerance 10 --max-dark-fraction 0.2 0.001)
        add_test(NAME prism_scene_features_normal_map_silhouette_centre
            COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/scene_features/normal_map_silhouette.exr"
                --expect-mean 0.896 --mean-tolerance 0.005 --crop 300 108 340 148)
        set_tests_properties(prism_scene_features_normal_map_silhouette_dark
            prism_scene_features_normal_map_silhouette_centre PROPERTIES
            FIXTURES_REQUIRED prism_scene_features_normal_map_silhouette)
        # Textured emitters are lights: next-event estimation (the emission
        # evaluated at each light sample, per-triangle densities) agrees with
        # BSDF sampling only on the floor they light. The MIS render is also
        # the CPU side of the Vulkan parity test below.
        set(_prism_textured_emitter "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/textured_emitter.usda")
        foreach(_case "mis;256" "bsdf;16384")
            list(GET _case 0 _sampling)
            list(GET _case 1 _spp)
            add_test(NAME prism_scene_features_textured_emitter_${_sampling}_render
                COMMAND PrismRT --scene "${_prism_textured_emitter}" --camera /World/Camera --width 64 --height 64
                    --spp ${_spp} ${_prism_fixed_sampling} --device cpu --environment-sampling ${_sampling}
                    --max-sample-radiance 0 --max-indirect-radiance 0
                    --output "${CMAKE_BINARY_DIR}/scene_features/textured_emitter_${_sampling}.exr")
            set_tests_properties(prism_scene_features_textured_emitter_${_sampling}_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                FIXTURES_SETUP prism_scene_features_textured_emitter_${_sampling})
        endforeach()
        add_test(NAME prism_scene_features_textured_emitter_consistency
            COMMAND prism_scene_features_test textured_emitter_consistency
                "${CMAKE_BINARY_DIR}/scene_features/textured_emitter_mis.exr"
                "${CMAKE_BINARY_DIR}/scene_features/textured_emitter_bsdf.exr")
        set_tests_properties(prism_scene_features_textured_emitter_consistency PROPERTIES
            FIXTURES_REQUIRED "prism_scene_features_textured_emitter_mis;prism_scene_features_textured_emitter_bsdf")
        # The native texture sampler (PRISM_TEXTURE_SAMPLER=native) gives
        # OpenImageIO's values bit for bit: the textured emitter (lights and
        # direct views of the checker) and a noise texture at a grazing
        # angle (MIP blends and anisotropy) render identically with either.
        set(_prism_texture_mips_cpu "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/texture_mips.usda")
        foreach(_sampler oiio native)
            add_test(NAME prism_texture_sampler_${_sampler}_emitter_render
                COMMAND PrismRT --scene "${_prism_textured_emitter}" --camera /World/Camera --width 64 --height 64
                    --spp 64 --seed 1 ${_prism_fixed_sampling} --device cpu --max-sample-radiance 0 --max-indirect-radiance 0
                    --output "${CMAKE_BINARY_DIR}/texture_sampler/emitter_${_sampler}.exr")
            add_test(NAME prism_texture_sampler_${_sampler}_mips_render
                COMMAND PrismRT --scene "${_prism_texture_mips_cpu}" --camera /World/Camera --width 128 --height 96
                    --spp 16 --seed 1 ${_prism_fixed_sampling} --device cpu --max-sample-radiance 0 --max-indirect-radiance 0
                    --output "${CMAKE_BINARY_DIR}/texture_sampler/mips_${_sampler}.exr")
            foreach(_scene emitter mips)
                set_tests_properties(prism_texture_sampler_${_sampler}_${_scene}_render PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu;PRISM_TEXTURE_SAMPLER=${_sampler}"
                    FIXTURES_SETUP prism_texture_sampler_${_sampler}_${_scene}
                    FAIL_REGULAR_EXPRESSION "magenta error material")
            endforeach()
        endforeach()
        foreach(_scene emitter mips)
            add_test(NAME prism_texture_sampler_${_scene}_exact
                COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/texture_sampler/${_scene}_oiio.exr"
                    "${CMAKE_BINARY_DIR}/texture_sampler/${_scene}_native.exr" --exact)
            set_tests_properties(prism_texture_sampler_${_scene}_exact PROPERTIES
                FIXTURES_REQUIRED "prism_texture_sampler_oiio_${_scene};prism_texture_sampler_native_${_scene}")
        endforeach()
        if(PRISM_ENABLE_VULKAN)
            add_test(NAME prism_textured_emitter_vulkan_render
                COMMAND PrismRT --scene "${_prism_textured_emitter}" --camera /World/Camera --width 64 --height 64
                    --spp 256 ${_prism_fixed_sampling} --device vulkan --max-sample-radiance 0 --max-indirect-radiance 0
                    --output "${CMAKE_BINARY_DIR}/scene_features/textured_emitter_vulkan.exr")
            set_tests_properties(prism_textured_emitter_vulkan_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment}"
                FIXTURES_SETUP prism_textured_emitter_vulkan
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
            # The directly seen checker's filtered texels differ between the
            # devices, the CPU's filter against the GPU sampler's (NRMSE 0.067;
            # the bound leaves a fifth more for other drivers' samplers); the
            # floor agrees within 0.4% per band, the mean within 0.1%.
            # (Skipped on a CPU implementation of Vulkan: compare_hardware_vulkan.cmake.)
            add_test(NAME prism_textured_emitter_vulkan_parity
                COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> -DCOMPARE=$<TARGET_FILE:prism_compare_images>
                    "-DREASON=its texture filtering differs"
                    "-DA=${CMAKE_BINARY_DIR}/scene_features/textured_emitter_mis.exr"
                    "-DB=${CMAKE_BINARY_DIR}/scene_features/textured_emitter_vulkan.exr"
                    "-DARGS=--tolerance 0.08 --mean-tolerance 0.005" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/compare_hardware_vulkan.cmake")
            set_tests_properties(prism_textured_emitter_vulkan_parity PROPERTIES
                ENVIRONMENT "${_prism_test_environment}" SKIP_REGULAR_EXPRESSION "skipped:"
                FIXTURES_REQUIRED "prism_scene_features_textured_emitter_mis;prism_textured_emitter_vulkan")
            # The CPU's filter in software (--gpu-texture-filter reference):
            # the checker's filtered texels are the CPU's to float rounding
            # (NRMSE 1e-6; the sampler's 0.067). The bound leaves room for
            # other GPUs' arithmetic and fails on any difference in filtering.
            add_test(NAME prism_textured_emitter_vulkan_reference_render
                COMMAND PrismRT --scene "${_prism_textured_emitter}" --camera /World/Camera --width 64 --height 64
                    --spp 256 ${_prism_fixed_sampling} --device vulkan --max-sample-radiance 0 --max-indirect-radiance 0
                    --gpu-texture-filter reference
                    --output "${CMAKE_BINARY_DIR}/scene_features/textured_emitter_vulkan_reference.exr")
            set_tests_properties(prism_textured_emitter_vulkan_reference_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment}"
                FIXTURES_SETUP prism_textured_emitter_vulkan_reference
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
            add_test(NAME prism_textured_emitter_vulkan_reference_parity
                COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/scene_features/textured_emitter_mis.exr"
                    "${CMAKE_BINARY_DIR}/scene_features/textured_emitter_vulkan_reference.exr"
                    --tolerance 1e-4 --mean-tolerance 1e-4)
            set_tests_properties(prism_textured_emitter_vulkan_reference_parity PROPERTIES
                FIXTURES_REQUIRED "prism_scene_features_textured_emitter_mis;prism_textured_emitter_vulkan_reference")
            # An 8-bit noise texture on a plane seen at a grazing angle: the
            # coarse levels of the GPU copy's mip chain keep the texture's
            # mean, so the mean luminance agrees with the CPU's float mips.
            set(_prism_texture_mips "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/texture_mips.usda")
            foreach(_device cpu vulkan)
                add_test(NAME prism_texture_mips_${_device}_render
                    COMMAND PrismRT --scene "${_prism_texture_mips}" --camera /World/Camera --width 128 --height 96
                        --spp 64 --seed 1 ${_prism_fixed_sampling} --device ${_device} --max-sample-radiance 0 --max-indirect-radiance 0
                        --output "${CMAKE_BINARY_DIR}/texture_mips/${_device}.exr")
                set_tests_properties(prism_texture_mips_${_device}_render PROPERTIES
                    ENVIRONMENT "${_prism_test_environment}"
                    FIXTURES_SETUP prism_texture_mips_${_device}
                    FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
            endforeach()
            add_test(NAME prism_texture_mips_vulkan_parity
                COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/texture_mips/cpu.exr"
                    "${CMAKE_BINARY_DIR}/texture_mips/vulkan.exr" --tolerance 0.05 --mean-tolerance 0.003)
            set_tests_properties(prism_texture_mips_vulkan_parity PROPERTIES
                FIXTURES_REQUIRED "prism_texture_mips_cpu;prism_texture_mips_vulkan")
            # Several textured emitters (each its own program, evaluated at
            # light samples) and a rough tinted glass, the largest program:
            # its callable compiles within the driver budget (no CPU
            # fallback), and the image matches the CPU's but for the two
            # filters (NRMSE 0.079; the bound leaves a fifth more).
            set(_prism_emitters_glass "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/textured_emitters_glass.usda")
            foreach(_device cpu vulkan)
                add_test(NAME prism_textured_emitters_glass_${_device}_render
                    COMMAND PrismRT --scene "${_prism_emitters_glass}" --camera /World/Camera --width 64 --height 64
                        --spp 256 ${_prism_fixed_sampling} --device ${_device} --max-sample-radiance 0 --max-indirect-radiance 0
                        --output "${CMAKE_BINARY_DIR}/scene_features/textured_emitters_glass_${_device}.exr")
                set_tests_properties(prism_textured_emitters_glass_${_device}_render PROPERTIES
                    ENVIRONMENT "${_prism_test_environment}"
                    FIXTURES_SETUP prism_textured_emitters_glass_${_device}
                    FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
            endforeach()
            add_test(NAME prism_textured_emitters_glass_vulkan_parity
                COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> -DCOMPARE=$<TARGET_FILE:prism_compare_images>
                    "-DREASON=its texture filtering differs"
                    "-DA=${CMAKE_BINARY_DIR}/scene_features/textured_emitters_glass_cpu.exr"
                    "-DB=${CMAKE_BINARY_DIR}/scene_features/textured_emitters_glass_vulkan.exr"
                    "-DARGS=--tolerance 0.095 --mean-tolerance 0.01" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/compare_hardware_vulkan.cmake")
            set_tests_properties(prism_textured_emitters_glass_vulkan_parity PROPERTIES
                ENVIRONMENT "${_prism_test_environment}" SKIP_REGULAR_EXPRESSION "skipped:"
                FIXTURES_REQUIRED "prism_textured_emitters_glass_cpu;prism_textured_emitters_glass_vulkan")
            # The CPU's filter in software (--gpu-texture-filter reference):
            # equal lookups, so what remains is the noise of the two devices'
            # rough-glass paths (NRMSE 0.005, as with bilinear lookups); the
            # bounds leave half as much again.
            add_test(NAME prism_textured_emitters_glass_vulkan_reference_render
                COMMAND PrismRT --scene "${_prism_emitters_glass}" --camera /World/Camera --width 64 --height 64
                    --spp 256 ${_prism_fixed_sampling} --device vulkan --max-sample-radiance 0 --max-indirect-radiance 0
                    --gpu-texture-filter reference
                    --output "${CMAKE_BINARY_DIR}/scene_features/textured_emitters_glass_vulkan_reference.exr")
            set_tests_properties(prism_textured_emitters_glass_vulkan_reference_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment}"
                FIXTURES_SETUP prism_textured_emitters_glass_vulkan_reference
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
            add_test(NAME prism_textured_emitters_glass_vulkan_reference_parity
                COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/scene_features/textured_emitters_glass_cpu.exr"
                    "${CMAKE_BINARY_DIR}/scene_features/textured_emitters_glass_vulkan_reference.exr"
                    --tolerance 0.0075 --mean-tolerance 0.0025)
            set_tests_properties(prism_textured_emitters_glass_vulkan_reference_parity PROPERTIES
                FIXTURES_REQUIRED "prism_textured_emitters_glass_cpu;prism_textured_emitters_glass_vulkan_reference")
            # A thin-walled glass box: its backface scatters with the
            # surface's function (one copy of the code on both devices).
            set(_prism_thin_glass "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/thin_walled_glass.usda")
            foreach(_device cpu vulkan)
                add_test(NAME prism_thin_walled_glass_${_device}_render
                    COMMAND PrismRT --scene "${_prism_thin_glass}" --camera /World/Camera --width 64 --height 64
                        --spp 256 ${_prism_fixed_sampling} --device ${_device} --max-sample-radiance 0 --max-indirect-radiance 0
                        --output "${CMAKE_BINARY_DIR}/scene_features/thin_walled_glass_${_device}.exr")
                set_tests_properties(prism_thin_walled_glass_${_device}_render PROPERTIES
                    ENVIRONMENT "${_prism_test_environment}"
                    FIXTURES_SETUP prism_thin_walled_glass_${_device}
                    FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
            endforeach()
            add_test(NAME prism_thin_walled_glass_vulkan_parity
                COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/scene_features/thin_walled_glass_cpu.exr"
                    "${CMAKE_BINARY_DIR}/scene_features/thin_walled_glass_vulkan.exr"
                    --tolerance 0.15 --mean-tolerance 0.01)
            set_tests_properties(prism_thin_walled_glass_vulkan_parity PROPERTIES
                FIXTURES_REQUIRED "prism_thin_walled_glass_cpu;prism_thin_walled_glass_vulkan")
        endif()
        if(PRISM_ENABLE_METAL)
            # The CPU's filter in software on Metal, as the Vulkan reference
            # tests above, in both material layouts: the textured emitter's
            # filtered texels are the CPU's to float rounding, the glass keeps
            # the noise of the two devices' rough-glass paths.
            set(_prism_emitters_glass "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/textured_emitters_glass.usda")
            if(NOT PRISM_ENABLE_VULKAN)
                add_test(NAME prism_textured_emitters_glass_cpu_render
                    COMMAND PrismRT --scene "${_prism_emitters_glass}" --camera /World/Camera --width 64 --height 64
                        --spp 256 ${_prism_fixed_sampling} --device cpu --max-sample-radiance 0 --max-indirect-radiance 0
                        --output "${CMAKE_BINARY_DIR}/scene_features/textured_emitters_glass_cpu.exr")
                set_tests_properties(prism_textured_emitters_glass_cpu_render PROPERTIES
                    ENVIRONMENT "${_prism_test_environment}"
                    FIXTURES_SETUP prism_textured_emitters_glass_cpu
                    FAIL_REGULAR_EXPRESSION "magenta error material")
            endif()
            # Two images (textured_emitter_two_images.usda): the filter reads
            # each image's own record, not only the first image's.
            set(_prism_two_images "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/textured_emitter_two_images.usda")
            add_test(NAME prism_textured_emitter_two_images_cpu_render
                COMMAND PrismRT --scene "${_prism_two_images}" --camera /World/Camera --width 64 --height 64
                    --spp 256 ${_prism_fixed_sampling} --device cpu --max-sample-radiance 0 --max-indirect-radiance 0
                    --output "${CMAKE_BINARY_DIR}/scene_features/textured_emitter_two_images_cpu.exr")
            set_tests_properties(prism_textured_emitter_two_images_cpu_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment}"
                FIXTURES_SETUP prism_textured_emitter_two_images_cpu
                FAIL_REGULAR_EXPRESSION "magenta error material")
            foreach(_layout kernel callables)
                set(_env "")
                if(_layout STREQUAL "callables")
                    set(_env "PRISM_METAL_CALLABLES=1")
                endif()
                foreach(_case "textured_emitter;${_prism_textured_emitter};prism_scene_features_textured_emitter_mis;scene_features/textured_emitter_mis.exr;1e-4;1e-4"
                              "textured_emitters_glass;${_prism_emitters_glass};prism_textured_emitters_glass_cpu;scene_features/textured_emitters_glass_cpu.exr;0.0075;0.0025"
                              "textured_emitter_two_images;${_prism_two_images};prism_textured_emitter_two_images_cpu;scene_features/textured_emitter_two_images_cpu.exr;1e-4;1e-4")
                    list(GET _case 0 _name)
                    list(GET _case 1 _scene)
                    list(GET _case 2 _cpu_fixture)
                    list(GET _case 3 _cpu_image)
                    list(GET _case 4 _tolerance)
                    list(GET _case 5 _mean)
                    set(_test prism_${_name}_metal_${_layout}_reference)
                    add_test(NAME ${_test}_render
                        COMMAND PrismRT --scene "${_scene}" --camera /World/Camera --width 64 --height 64
                            --spp 256 ${_prism_fixed_sampling} --device metal --max-sample-radiance 0 --max-indirect-radiance 0
                            --gpu-texture-filter reference
                            --output "${CMAKE_BINARY_DIR}/scene_features/${_name}_metal_${_layout}_reference.exr")
                    set_tests_properties(${_test}_render PROPERTIES
                        ENVIRONMENT "${_prism_test_environment};${_env}"
                        FIXTURES_SETUP ${_test}
                        FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
                    add_test(NAME ${_test}_parity
                        COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/${_cpu_image}"
                            "${CMAKE_BINARY_DIR}/scene_features/${_name}_metal_${_layout}_reference.exr"
                            --tolerance ${_tolerance} --mean-tolerance ${_mean})
                    set_tests_properties(${_test}_parity PROPERTIES
                        FIXTURES_REQUIRED "${_cpu_fixture};${_test}")
                endforeach()
            endforeach()
        endif()
    endif()
    if(TARGET prism_render_settings_test)
        # Named channels and sane values in both frontends' products; the
        # crop matches its region of the full frame (Hydra accumulates it
        # progressively, a pass per sample).
        foreach(_frontend cli hydra)
            add_test(NAME prism_render_products_${_frontend}_channels
                COMMAND prism_render_settings_test --check-products
                    "${prism_parity_render_products_dir}/${_frontend}")
            set_tests_properties(prism_render_products_${_frontend}_channels PROPERTIES
                FIXTURES_REQUIRED prism_parity_render_products)
            add_test(NAME prism_render_crop_${_frontend}_test
                COMMAND prism_render_settings_test --check-crop
                    "${prism_parity_render_crop_dir}/${_frontend}/crop_full.exr"
                    "${prism_parity_render_crop_dir}/${_frontend}/crop_window.exr")
            set_tests_properties(prism_render_crop_${_frontend}_test PROPERTIES
                FIXTURES_REQUIRED prism_parity_render_crop)
        endforeach()
        # The CLI's --data-window renders a window of the image and takes
        # precedence over a product's authored dataWindowNDC.
        add_test(NAME prism_cli_data_window
            COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
                "-DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/data_window_flag.usda"
                -DCHECK=$<TARGET_FILE:prism_render_settings_test>
                "-DOUTPUT=${CMAKE_BINARY_DIR}/cli_data_window"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_data_window.cmake")
        set_tests_properties(prism_cli_data_window PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
    endif()
    # The validation scripts, headless on the CPU device.
    add_test(NAME prism_hydra_validate_script
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/validate.py"
            --build "${CMAKE_BINARY_DIR}" --config $<CONFIG> --spp 64 --device cpu
            --standalone $<TARGET_FILE:PrismRT> --hydra $<TARGET_FILE:prism_hydra_render>
            --compare $<TARGET_FILE:prism_compare_images>)
    add_test(NAME prism_hydra_validate_exports_script
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/validate_exports.py"
            --build "${CMAKE_BINARY_DIR}" --config $<CONFIG> --spp 64 --inoneweekend-spp 256 --device cpu
            --standalone $<TARGET_FILE:PrismRT> --hydra $<TARGET_FILE:prism_hydra_render>
            --compare $<TARGET_FILE:prism_compare_images>)
    set_tests_properties(prism_hydra_validate_script prism_hydra_validate_exports_script PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu" TIMEOUT 1800)
endif()

# The texture size limit (prism:materials:textureSizeLimit, --texture-size-limit;
# tests/hydra/fixtures/texture_size_limit.usda): both loaders with a limit of 4
# texels, which differs from the render without one except where the camera sees
# the light's texture. The viewport's own limit
# (prism:materials:viewportTextureSizeLimit) gives an interactive Hydra host the
# picture the command line has with that limit, and a batch host ignores it. A
# limit that a host sets or takes away between two renders gives the picture of
# one that was there from the start. texture_size_limit_images.usda: each UDIM
# tile on its own, and one file read by a light and by a material. On the GPU
# devices with the CPU's filter: each device leaves out the same levels.
if(TARGET prism_hydra_render AND TARGET prism_compare_images)
    set(_prism_size_limit_view WIDTH 96 HEIGHT 48 SPP 64)
    set(_prism_size_limit_scene SCENE tests/hydra/fixtures/texture_size_limit.usda)
    set(_prism_size_limit_images SCENE tests/hydra/fixtures/texture_size_limit_images.usda)
    prism_add_parity_fixture(NAME texture_size_limit ${_prism_size_limit_scene} ${_prism_size_limit_view}
        ARGS --texture-size-limit 4)
    prism_add_parity_fixture(NAME texture_size_limit_none ${_prism_size_limit_scene} ${_prism_size_limit_view})
    prism_add_parity_fixture(NAME texture_size_limit_viewport ${_prism_size_limit_scene} ${_prism_size_limit_view}
        CLI_ARGS --texture-size-limit 4
        HYDRA_ARGS --texture-size-limit 64 --viewport-texture-size-limit 4)
    prism_add_parity_fixture(NAME texture_size_limit_batch ${_prism_size_limit_scene} ${_prism_size_limit_view}
        CLI_ARGS --texture-size-limit 4
        HYDRA_ARGS --enable-interactive false --texture-size-limit 4 --viewport-texture-size-limit 64)
    prism_add_parity_fixture(NAME texture_size_limit_set_live ${_prism_size_limit_scene} ${_prism_size_limit_view}
        CLI_ARGS --texture-size-limit 4
        HYDRA_ARGS --change-texture-size-limit 4)
    prism_add_parity_fixture(NAME texture_size_limit_unset_live ${_prism_size_limit_scene} ${_prism_size_limit_view}
        HYDRA_ARGS --texture-size-limit 4 --change-texture-size-limit 0)
    prism_add_parity_fixture(NAME texture_size_limit_images ${_prism_size_limit_images} ${_prism_size_limit_view}
        ARGS --texture-size-limit 4)
    prism_add_parity_fixture(NAME texture_size_limit_images_none ${_prism_size_limit_images} ${_prism_size_limit_view})
    # The parts that a limit changes (differs) and leaves alone (same), as
    # fixture:part:what:crop.
    set(_prism_size_limit_parts
        "texture_size_limit:light:same:52 4 92 22" "texture_size_limit:panel:differs:4 4 44 44"
        "texture_size_limit:cutout:differs:52 26 92 44"
        "texture_size_limit_images:tile_1001:differs:4 4 44 22" "texture_size_limit_images:tile_1002:same:4 26 44 44"
        "texture_size_limit_images:material:differs:52 4 92 22" "texture_size_limit_images:light:same:52 26 92 44")
    foreach(_loader cli hydra)
        foreach(_part IN LISTS _prism_size_limit_parts)
            string(REPLACE ":" ";" _part "${_part}")
            list(GET _part 0 _fixture)
            list(GET _part 1 _name)
            list(GET _part 2 _what)
            list(GET _part 3 _crop)
            separate_arguments(_crop)
            set(_expected --exact)
            if(_what STREQUAL "differs")
                set(_expected --tolerance 0.1 --mean-tolerance 1 --expect-difference)
            endif()
            add_test(NAME prism_${_fixture}_${_loader}_${_name}
                COMMAND prism_compare_images "${prism_parity_${_fixture}_none_dir}/${_loader}/image.exr"
                    "${prism_parity_${_fixture}_dir}/${_loader}/image.exr" ${_expected} --crop ${_crop})
            set_tests_properties(prism_${_fixture}_${_loader}_${_name} PROPERTIES
                FIXTURES_REQUIRED "prism_parity_${_fixture};prism_parity_${_fixture}_none")
        endforeach()
    endforeach()
    # --expect-difference fails without a difference, and without an image.
    set(_prism_size_limit_image "${prism_parity_texture_size_limit_dir}/cli/image.exr")
    add_test(NAME prism_compare_images_expects_difference_same
        COMMAND prism_compare_images "${_prism_size_limit_image}" "${_prism_size_limit_image}" --expect-difference)
    add_test(NAME prism_compare_images_expects_difference_missing
        COMMAND prism_compare_images "${_prism_size_limit_image}" "${prism_parity_texture_size_limit_dir}/missing.exr"
            --expect-difference)
    set_tests_properties(prism_compare_images_expects_difference_same PROPERTIES
        FIXTURES_REQUIRED prism_parity_texture_size_limit PASS_REGULAR_EXPRESSION "The images are the same")
    set_tests_properties(prism_compare_images_expects_difference_missing PROPERTIES
        FIXTURES_REQUIRED prism_parity_texture_size_limit WILL_FAIL TRUE)
    foreach(_device vulkan metal)
        string(TOUPPER "PRISM_ENABLE_${_device}" _enabled)
        if(NOT ${_enabled})
            continue()
        endif()
        set(_streaming true)
        if(_device STREQUAL "vulkan")
            list(APPEND _streaming false)
        endif()
        foreach(_streams IN LISTS _streaming)
            set(_whole "")
            if(NOT _streams)
                set(_whole _whole)
            endif()
            set(_reference --gpu-texture-filter reference --texture-streaming ${_streams})
            prism_add_parity_fixture(NAME texture_size_limit${_whole}_${_device} ${_prism_size_limit_scene}
                ${_prism_size_limit_view} ARGS --texture-size-limit 4
                CLI_ARGS ${_reference} CLI_DEVICE ${_device} TOLERANCE 0.02)
            prism_add_parity_fixture(NAME texture_size_limit_images${_whole}_${_device} ${_prism_size_limit_images}
                ${_prism_size_limit_view} ARGS --texture-size-limit 4
                CLI_ARGS ${_reference} CLI_DEVICE ${_device} TOLERANCE 0.02)
        endforeach()
        # Set and unset between two renders, the GPU device in the Hydra host.
        prism_add_parity_fixture(NAME texture_size_limit_set_live_${_device} ${_prism_size_limit_scene}
            ${_prism_size_limit_view} CLI_ARGS --texture-size-limit 4
            HYDRA_ARGS --gpu-texture-filter reference --change-texture-size-limit 4
            HYDRA_DEVICE ${_device} TOLERANCE 0.02)
        prism_add_parity_fixture(NAME texture_size_limit_unset_live_${_device} ${_prism_size_limit_scene}
            ${_prism_size_limit_view}
            HYDRA_ARGS --gpu-texture-filter reference --texture-size-limit 4 --change-texture-size-limit 0
            HYDRA_DEVICE ${_device} TOLERANCE 0.02)
    endforeach()
endif()

# Texture coordinates without an area (tests/hydra/fixtures/constant_coordinates.usda),
# constant ones, ones along a line and none: planes that read white parts of a mostly
# black texture are white, on every device.
if(TARGET prism_hydra_render AND TARGET prism_compare_images)
    foreach(_device cpu vulkan metal)
        string(TOUPPER ${_device} _option)
        if(NOT _device STREQUAL "cpu" AND NOT PRISM_ENABLE_${_option})
            continue()
        endif()
        set(_name constant_coordinates)
        if(NOT _device STREQUAL "cpu")
            set(_name constant_coordinates_${_device})
        endif()
        prism_add_parity_fixture(NAME ${_name} SCENE tests/hydra/fixtures/constant_coordinates.usda
            WIDTH 96 HEIGHT 32 SPP 16 CLI_DEVICE ${_device} HYDRA_DEVICE ${_device})
        foreach(_case "point:4,4,28,28" "line:36,4,60,28" "none:68,4,92,28")
            string(REPLACE ":" ";" _parts "${_case}")
            list(GET _parts 0 _plane)
            list(GET _parts 1 _crop)
            string(REPLACE "," ";" _crop "${_crop}")
            add_test(NAME prism_${_name}_${_plane}
                COMMAND prism_compare_images "${prism_parity_${_name}_dir}/cli/image.exr"
                    --expect-mean 0.95 --mean-tolerance 0.02 --crop ${_crop})
            set_tests_properties(prism_${_name}_${_plane} PROPERTIES FIXTURES_REQUIRED prism_parity_${_name})
        endforeach()
    endforeach()
endif()

# The means of regions ("name:x0,y0,x1,y1:mean") of a fixture's image: on the CPU from
# both loaders, and on each GPU device from the command line; there the delegate's image
# is compared with the CPU's.
function(prism_add_region_fixture NAME WIDTH HEIGHT)
    set(_args SCENE tests/hydra/fixtures/${NAME}.usda WIDTH ${WIDTH} HEIGHT ${HEIGHT} SPP 64 NO_DOME)
    prism_add_parity_fixture(NAME ${NAME} ${_args})
    set(_images "cli|${NAME}|cli" "hydra|${NAME}|hydra")
    foreach(_device vulkan metal)
        string(TOUPPER ${_device} _option)
        if(PRISM_ENABLE_${_option})
            prism_add_parity_fixture(NAME ${NAME}_${_device} ${_args} TOLERANCE 0.05 MEAN_TOLERANCE 0.01 CLI_DEVICE ${_device})
            list(APPEND _images "${_device}|${NAME}_${_device}|cli")
            prism_add_parity_fixture(NAME ${NAME}_hydra_${_device} ${_args} TOLERANCE 0.05 MEAN_TOLERANCE 0.01
                HYDRA_DEVICE ${_device})
        endif()
    endforeach()
    foreach(_image IN LISTS _images)
        string(REPLACE "|" ";" _parts "${_image}")
        list(GET _parts 0 _name)
        list(GET _parts 1 _fixture)
        list(GET _parts 2 _loader)
        foreach(_case IN LISTS ARGN)
            string(REPLACE ":" ";" _parts "${_case}")
            list(GET _parts 0 _region)
            list(GET _parts 1 _crop)
            string(REPLACE "," ";" _crop "${_crop}")
            list(GET _parts 2 _mean)
            add_test(NAME prism_${NAME}_${_name}_${_region}
                COMMAND prism_compare_images "${prism_parity_${_fixture}_dir}/${_loader}/image.exr"
                    --expect-mean ${_mean} --mean-tolerance 0.01 --crop ${_crop})
            set_tests_properties(prism_${NAME}_${_name}_${_region} PROPERTIES
                FIXTURES_REQUIRED prism_parity_${_fixture})
        endforeach()
    endforeach()
endfunction()

# The wrap modes of UsdUVTexture, both loaders and each GPU device with both texture
# filters: "black" is clear outside the image (the dome shows, at a luminance of
# 0.2076), alone, beside other modes and around UDIM tiles; the scale and the bias
# apply there too; the fallback stays for a file that is missing or not an image; and
# "useMetadata" and no wrap mode at all are "black" for a file that names none.
# texture_wrap_defaults: the modes a file names for itself (an OpenEXR file with
# "mirror,black", a PNG file with "repeat" and "clamp"), an authored mode beside
# them, UDIM tiles without a mode, and nodes of a MaterialX document or type, which
# keep MaterialX's default (periodic).
if(TARGET prism_hydra_render AND TARGET prism_compare_images)
    set(_prism_wrap_cases_texture_wrap_modes
        "black:2,2,6,30:0.2076" "black_image:10,10,14,14:0.7782"
        "black_repeat:42,2,46,6:0.4416" "black_repeat_beside:34,2,38,30:0.2076"
        "clamp_black:66,10,70,14:0.7782" "clamp_black_above:74,2,92,6:0.2076"
        "scale_bias:98,2,102,30:0.1860"
        "use_metadata:2,34,6,62:0.2076" "use_metadata_image:10,42,14,46:0.7782"
        "unset:34,34,38,62:0.2076" "unset_image:42,42,46,46:0.7782"
        "fallback:66,34,78,62:0.5001" "fallback_unreadable:82,34,94,62:0.5001"
        "tile:114,42,120,54:0.2749" "tiles_beside:124,34,127,62:0.2076")
    set(_prism_wrap_cases_texture_wrap_defaults
        "file_mirror:2,10,6,14:0.7781" "file_black:2,2,30,6:0.2076"
        "file_repeat:34,10,38,14:0.6365" "file_clamp:42,2,46,6:0.7782"
        "one_authored:66,10,70,14:0.7781" "one_authored_repeat:74,2,78,6:0.4417"
        "tile:102,11,107,20:0.3520" "tiles_above:98,2,126,6:0.2076"
        "definition:2,42,6,46:0.6365" "document:34,42,38,46:0.4301" "document_image:66,42,70,46:0.6365"
        "definition_metadata:98,34,102,62:0.2076")
    foreach(_wrap IN ITEMS texture_wrap_modes texture_wrap_defaults)
        set(_prism_wrap_modes_args SCENE tests/hydra/fixtures/${_wrap}.usda WIDTH 128 HEIGHT 64 NO_DOME)
        prism_add_parity_fixture(NAME ${_wrap} ${_prism_wrap_modes_args})
        set(_prism_wrap_modes_images "cli|${_wrap}|cli" "hydra|${_wrap}|hydra")
        set(_prism_wrap_modes_devices "")
        if(PRISM_ENABLE_VULKAN)
            list(APPEND _prism_wrap_modes_devices vulkan)
        endif()
        if(PRISM_ENABLE_METAL)
            list(APPEND _prism_wrap_modes_devices metal)
        endif()
        foreach(_device IN LISTS _prism_wrap_modes_devices)
            foreach(_filter hardware reference)
                prism_add_parity_fixture(NAME ${_wrap}_${_filter}_${_device} ${_prism_wrap_modes_args}
                    TOLERANCE 0.05 MEAN_TOLERANCE 0.01 CLI_DEVICE ${_device} CLI_ARGS --gpu-texture-filter ${_filter})
                list(APPEND _prism_wrap_modes_images
                    "${_filter}_${_device}|${_wrap}_${_filter}_${_device}|cli")
            endforeach()
            prism_add_parity_fixture(NAME ${_wrap}_hydra_${_device} ${_prism_wrap_modes_args}
                TOLERANCE 0.05 MEAN_TOLERANCE 0.01 HYDRA_DEVICE ${_device})
            list(APPEND _prism_wrap_modes_images "hydra_${_device}|${_wrap}_hydra_${_device}|hydra")
        endforeach()
        foreach(_image IN LISTS _prism_wrap_modes_images)
            string(REPLACE "|" ";" _parts "${_image}")
            list(GET _parts 0 _name)
            list(GET _parts 1 _fixture)
            list(GET _parts 2 _loader)
            foreach(_case IN LISTS _prism_wrap_cases_${_wrap})
                string(REPLACE ":" ";" _parts "${_case}")
                list(GET _parts 0 _region)
                list(GET _parts 1 _crop)
                string(REPLACE "," ";" _crop "${_crop}")
                list(GET _parts 2 _mean)
                add_test(NAME prism_${_wrap}_${_name}_${_region}
                    COMMAND prism_compare_images "${prism_parity_${_fixture}_dir}/${_loader}/image.exr"
                        --expect-mean ${_mean} --mean-tolerance 0.004 --max-deviation 0.004 --crop ${_crop})
                set_tests_properties(prism_${_wrap}_${_name}_${_region} PROPERTIES
                    FIXTURES_REQUIRED prism_parity_${_fixture})
            endforeach()
        endforeach()
    endforeach()
    # texture_wrap_normal: a normal map outside its image gives the normal (-1, -1, -1)
    # with the scale 2 and the bias -1, as an authored normal of that value.
    # texture_wrap_shadow: a cutout throws no shadow outside its image.
    prism_add_region_fixture(texture_wrap_normal 96 32
        "outside:2,2,30,30:0.4330" "value:34,2,62,30:0.4330" "tilted:66,2,94,30:0.4964")
    prism_add_region_fixture(texture_wrap_shadow 64 64
        "image:18,18,46,46:0.0" "above:2,2,62,14:0.5" "beside:2,18,14,46:0.5")
    # A glTF texture repeats without a sampler (left) and with one that names no mode
    # (right), and so does an OBJ map: neither takes the default of USD.
    foreach(_scene gltf obj)
        set(_image "${CMAKE_BINARY_DIR}/texture_wrap_defaults/${_scene}.exr")
        add_test(NAME prism_texture_wrap_defaults_${_scene}_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/texture_wrap_defaults/repeat.${_scene}"
                --camera-position 0,0,10 --camera-target 0,0,0 --vfov 5.72481 --width 64 --height 32 --spp 16
                --device cpu ${_prism_fixed_sampling} --seed 0 --output "${_image}")
        set_tests_properties(prism_texture_wrap_defaults_${_scene}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_texture_wrap_defaults_${_scene})
        set(_cases "beside:2,10,6,14:0.4301" "above:10,2,14,6:0.2330")
        if(_scene STREQUAL "gltf")
            list(APPEND _cases "sampler_beside:34,10,38,14:0.4301" "sampler_above:42,2,46,6:0.2330")
        endif()
        foreach(_case IN LISTS _cases)
            string(REPLACE ":" ";" _parts "${_case}")
            list(GET _parts 0 _region)
            list(GET _parts 1 _crop)
            string(REPLACE "," ";" _crop "${_crop}")
            list(GET _parts 2 _mean)
            add_test(NAME prism_texture_wrap_defaults_${_scene}_${_region}
                COMMAND prism_compare_images "${_image}"
                    --expect-mean ${_mean} --mean-tolerance 0.004 --max-deviation 0.004 --crop ${_crop})
            set_tests_properties(prism_texture_wrap_defaults_${_scene}_${_region} PROPERTIES
                FIXTURES_REQUIRED prism_texture_wrap_defaults_${_scene})
        endforeach()
    endforeach()
    # The edges of images that are clear outside [0, 1], on planes that end with
    # them: as clamped images, not blended with the opposite edge, and not clear where
    # the coordinates are a few rounding steps past it.
    set(_prism_wrap_borders "texture_wrap_border||cpu")
    foreach(_device IN LISTS _prism_wrap_modes_devices)
        list(APPEND _prism_wrap_borders "texture_wrap_border_${_device}|TOLERANCE 0.05 MEAN_TOLERANCE 0.01|${_device}")
        prism_add_parity_fixture(NAME texture_wrap_border_hydra_${_device} SCENE tests/hydra/fixtures/texture_wrap_border.usda
            WIDTH 128 HEIGHT 32 NO_DOME TOLERANCE 0.05 MEAN_TOLERANCE 0.01 HYDRA_DEVICE ${_device})
    endforeach()
    foreach(_border IN LISTS _prism_wrap_borders)
        string(REPLACE "|" ";" _parts "${_border}")
        list(GET _parts 0 _name)
        list(GET _parts 1 _tolerance)
        list(GET _parts 2 _device)
        separate_arguments(_tolerance)
        foreach(_scene texture_wrap_border texture_wrap_border_clamp)
            string(REPLACE texture_wrap_border ${_scene} _fixture "${_name}")
            prism_add_parity_fixture(NAME ${_fixture} SCENE tests/hydra/fixtures/${_scene}.usda WIDTH 128 HEIGHT 32
                NO_DOME CLI_DEVICE ${_device} ${_tolerance})
        endforeach()
        string(REPLACE texture_wrap_border texture_wrap_border_clamp _fixture "${_name}")
        if(_device STREQUAL "cpu")
            set(_compare --exact)
        else()
            set(_compare --tolerance 0.002 --mean-tolerance 0.002)
        endif()
        add_test(NAME prism_${_name}_clamped
            COMMAND prism_compare_images "${prism_parity_${_name}_dir}/cli/image.exr"
                "${prism_parity_${_fixture}_dir}/cli/image.exr" ${_compare})
        set_tests_properties(prism_${_name}_clamped PROPERTIES
            FIXTURES_REQUIRED "prism_parity_${_name};prism_parity_${_fixture}")
    endforeach()
endif()

# The primvar readers of the types int, normal, point and vector: the primvar, of each
# interpolation, and the fallback (integer primvars are not read: the fallback only).
if(TARGET prism_hydra_render AND TARGET prism_compare_images)
    prism_add_region_fixture(primvar_reader_types 384 32
        "normal:4,4,28,28:0.25" "normal_fallback:36,4,60,28:0.6" "point:68,4,92,28:0.25" "point_fallback:100,4,124,28:0.6"
        "vector:132,4,156,28:0.25" "vector_fallback:164,4,188,28:0.6" "int_one:196,4,220,28:1.0" "int_zero:228,4,252,28:0.0"
        "int_authored:260,4,284,28:1.0" "normal_vertex_left:290,4,294,28:0.275" "normal_vertex_right:314,4,318,28:0.725" "point_corners_left:322,4,326,28:0.725"
        "point_corners_right:346,4,350,28:0.275" "vector_faces_left:354,4,366,28:0.25" "vector_faces_right:370,4,382,28:0.75")
endif()

# Nodes of the UsdPreviewSurface specification under a MaterialX surface, and the colour
# output of a texture as its normal.
if(TARGET prism_hydra_render AND TARGET prism_compare_images)
    prism_add_region_fixture(preview_nodes_materialx_surface 128 32
        "upper_left:4,4,12,12:0.7782" "lower_right:20,20,28,28:0.2999" "transform:36,4,58,28:0.4417"
        "normal:68,4,92,28:0.85" "normal_value:100,4,124,28:0.85")
endif()

# A UsdUVTexture without texture coordinates: one point of its image,
# and the whole image for a node of the MaterialX type.
if(TARGET prism_hydra_render AND TARGET prism_compare_images)
    prism_add_region_fixture(texture_coordinates_default 96 32
        "usd:4,4,28,28:0.4417" "authored:36,4,60,28:0.6365" "materialx_upper_left:68,4,76,12:0.7782"
        "materialx_lower_right:84,20,92,28:0.2999")
endif()

# Texture filtering of sRGB images: one-texel black and white stripes seen 16
# texels to a pixel average to 0.5 linear only when the texels are decoded
# before the mips and bilinear taps average them (0.214 otherwise), and stay
# smooth only when minified texels are filtered rather than point-sampled.
# USD (tests/hydra/fixtures/texture_filtering.usda): both loaders; the left
# plane is a UsdPreviewSurface (its diffuse reflects slightly less than its
# albedo), the right one a MaterialX image tagged srgb_texture. glTF
# (texture_filtering/stripes.gltf): a base colour texture with a linear
# sampler (left) and one whose magFilter alone is NEAREST (right), which
# filters as the linear one.
if(TARGET prism_hydra_render AND TARGET prism_compare_images)
    prism_add_parity_fixture(NAME texture_filtering SCENE tests/hydra/fixtures/texture_filtering.usda
        WIDTH 64 HEIGHT 32 SPP 256)
    set(_prism_texture_filtering_cases
        "preview:2,2,30,30:0.476" "image:34,2,62,30:0.5")
    foreach(_loader cli hydra)
        foreach(_case IN LISTS _prism_texture_filtering_cases)
            string(REPLACE ":" ";" _parts "${_case}")
            list(GET _parts 0 _name)
            list(GET _parts 1 _crop)
            string(REPLACE "," ";" _crop "${_crop}")
            list(GET _parts 2 _mean)
            add_test(NAME prism_texture_filtering_${_loader}_${_name}
                COMMAND prism_compare_images "${prism_parity_texture_filtering_dir}/${_loader}/image.exr"
                    --expect-mean ${_mean} --mean-tolerance 0.01 --max-deviation 0.003 --crop ${_crop})
            set_tests_properties(prism_texture_filtering_${_loader}_${_name} PROPERTIES
                FIXTURES_REQUIRED prism_parity_texture_filtering)
        endforeach()
    endforeach()
    set(_prism_texture_filtering "${CMAKE_BINARY_DIR}/texture_filtering")
    set(_prism_texture_filtering_gltf_args
        --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/texture_filtering/stripes.gltf"
        --camera-position 0,0,10 --camera-target 0,0,0 --vfov 5.72481 --width 64 --height 32 --spp 256
        --env-color 1,1,1 ${_prism_fixed_sampling} --seed 0)
    set(_prism_texture_filtering_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_texture_filtering_devices vulkan)
    endif()
    foreach(_device IN LISTS _prism_texture_filtering_devices)
        add_test(NAME prism_texture_filtering_gltf_${_device}_render
            COMMAND PrismRT ${_prism_texture_filtering_gltf_args} --device ${_device}
                --output "${_prism_texture_filtering}/gltf_${_device}.exr")
        set_tests_properties(prism_texture_filtering_gltf_${_device}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_texture_filtering_gltf_${_device}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
    endforeach()
    foreach(_case "linear:2,2,30,30" "nearest_magnification:34,2,62,30")
        string(REPLACE ":" ";" _parts "${_case}")
        list(GET _parts 0 _name)
        list(GET _parts 1 _crop)
        string(REPLACE "," ";" _crop "${_crop}")
        add_test(NAME prism_texture_filtering_gltf_${_name}
            COMMAND prism_compare_images "${_prism_texture_filtering}/gltf_cpu.exr"
                --expect-mean 0.5 --mean-tolerance 0.01 --max-deviation 0.003 --crop ${_crop})
        set_tests_properties(prism_texture_filtering_gltf_${_name} PROPERTIES
            FIXTURES_REQUIRED prism_texture_filtering_gltf_cpu)
    endforeach()
    # The GPU reads the same prepared (decoded) texels in its own mip copy.
    # Both devices agree within 0.4% here, untextured planes included.
    if(PRISM_ENABLE_VULKAN)
        add_test(NAME prism_texture_filtering_usd_vulkan_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/texture_filtering.usda"
                --camera /World/Camera --width 64 --height 32 --spp 256 ${_prism_fixed_sampling} --seed 0
                --device vulkan --output "${_prism_texture_filtering}/usd_vulkan.exr")
        set_tests_properties(prism_texture_filtering_usd_vulkan_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_texture_filtering_usd_vulkan
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        add_test(NAME prism_texture_filtering_usd_vulkan_parity
            COMMAND prism_compare_images "${prism_parity_texture_filtering_dir}/cli/image.exr"
                "${_prism_texture_filtering}/usd_vulkan.exr" --tolerance 0.03 --mean-tolerance 0.01)
        set_tests_properties(prism_texture_filtering_usd_vulkan_parity PROPERTIES
            FIXTURES_REQUIRED "prism_parity_texture_filtering;prism_texture_filtering_usd_vulkan")
        add_test(NAME prism_texture_filtering_gltf_vulkan_parity
            COMMAND prism_compare_images "${_prism_texture_filtering}/gltf_cpu.exr"
                "${_prism_texture_filtering}/gltf_vulkan.exr" --tolerance 0.03 --mean-tolerance 0.01)
        set_tests_properties(prism_texture_filtering_gltf_vulkan_parity PROPERTIES
            FIXTURES_REQUIRED "prism_texture_filtering_gltf_cpu;prism_texture_filtering_gltf_vulkan")
    endif()
    # The stripes are all k/255, so a GPU stores them in 8-bit UNORM by default.
    # Its minified levels hold 0.5 as a dither of 127/255 and 128/255, so the
    # mean stays the CPU's (rounding every texel to 128/255 would be 0.4% brighter).
    # At --gpu-texture-precision 16 they keep 0.5: the GPU image is the CPU's
    # within 0.1% per pixel, which the 8-bit dither misses.
    set(_prism_texture_precision_devices "")
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_texture_precision_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_texture_precision_devices metal)
    endif()
    foreach(_device IN LISTS _prism_texture_precision_devices)
        add_test(NAME prism_texture_filtering_gltf_${_device}_8_render
            COMMAND PrismRT ${_prism_texture_filtering_gltf_args} --device ${_device} --gpu-texture-precision 8
                --output "${_prism_texture_filtering}/gltf_${_device}_8.exr")
        set_tests_properties(prism_texture_filtering_gltf_${_device}_8_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_texture_filtering_gltf_${_device}_8
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        add_test(NAME prism_texture_filtering_gltf_${_device}_8_parity
            COMMAND prism_compare_images "${_prism_texture_filtering}/gltf_cpu.exr"
                "${_prism_texture_filtering}/gltf_${_device}_8.exr" --tolerance 0.01 --mean-tolerance 0.0005)
        set_tests_properties(prism_texture_filtering_gltf_${_device}_8_parity PROPERTIES
            FIXTURES_REQUIRED "prism_texture_filtering_gltf_cpu;prism_texture_filtering_gltf_${_device}_8")
        add_test(NAME prism_texture_filtering_gltf_${_device}_16_render
            COMMAND PrismRT ${_prism_texture_filtering_gltf_args} --device ${_device} --gpu-texture-precision 16
                --output "${_prism_texture_filtering}/gltf_${_device}_16.exr")
        add_test(NAME prism_texture_filtering_usd_${_device}_16_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/texture_filtering.usda"
                --camera /World/Camera --width 64 --height 32 --spp 256 ${_prism_fixed_sampling} --seed 0
                --device ${_device} --gpu-texture-precision 16 --output "${_prism_texture_filtering}/usd_${_device}_16.exr")
        foreach(_scene gltf usd)
            set_tests_properties(prism_texture_filtering_${_scene}_${_device}_16_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_texture_filtering_${_scene}_${_device}_16
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        endforeach()
        add_test(NAME prism_texture_filtering_gltf_${_device}_16_parity
            COMMAND prism_compare_images "${_prism_texture_filtering}/gltf_cpu.exr"
                "${_prism_texture_filtering}/gltf_${_device}_16.exr" --tolerance 0.001 --mean-tolerance 0.001)
        set_tests_properties(prism_texture_filtering_gltf_${_device}_16_parity PROPERTIES
            FIXTURES_REQUIRED "prism_texture_filtering_gltf_cpu;prism_texture_filtering_gltf_${_device}_16")
        add_test(NAME prism_texture_filtering_usd_${_device}_16_parity
            COMMAND prism_compare_images "${prism_parity_texture_filtering_dir}/cli/image.exr"
                "${_prism_texture_filtering}/usd_${_device}_16.exr" --tolerance 0.001 --mean-tolerance 0.001)
        set_tests_properties(prism_texture_filtering_usd_${_device}_16_parity PROPERTIES
            FIXTURES_REQUIRED "prism_parity_texture_filtering;prism_texture_filtering_usd_${_device}_16")
    endforeach()
    # The same stripes read as data (texture_filtering_raw.usda: no colour
    # conversion in a lin_rec709 working space), whose GPU copy keeps 8-bit
    # UNORM texels: at --gpu-texture-precision 16 the GPU devices read them
    # from the 16-bit copy the texture service writes beside it
    # (<key>.u16.gpu), which each run's own cache shows (none at 8).
    if(_prism_texture_precision_devices)
        set(_prism_texture_raw_args --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/texture_filtering_raw.usda"
            --camera /World/Camera --width 64 --height 32 --spp 256 ${_prism_fixed_sampling} --seed 0
            --working-space lin_rec709)
        set(_prism_texture_raw_runs "cpu:8")
        foreach(_device IN LISTS _prism_texture_precision_devices)
            list(APPEND _prism_texture_raw_runs "${_device}:16")
        endforeach()
        foreach(_device IN LISTS _prism_texture_precision_devices)
            list(APPEND _prism_texture_raw_runs "${_device}:8")
        endforeach()
        foreach(_run IN LISTS _prism_texture_raw_runs)
            string(REPLACE ":" ";" _parts "${_run}")
            list(GET _parts 0 _device)
            list(GET _parts 1 _bits)
            set(_name prism_texture_filtering_raw_${_device}_${_bits})
            set(_cache "${_prism_texture_filtering}/raw_cache_${_device}_${_bits}")
            add_test(NAME ${_name}_clean COMMAND ${CMAKE_COMMAND} -E rm -rf "${_cache}")
            set_tests_properties(${_name}_clean PROPERTIES FIXTURES_SETUP ${_name}_clean)
            add_test(NAME ${_name}_render
                COMMAND PrismRT ${_prism_texture_raw_args} --device ${_device} --gpu-texture-precision ${_bits}
                    --output "${_prism_texture_filtering}/raw_${_device}_${_bits}.exr")
            set_tests_properties(${_name}_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_cache}"
                FIXTURES_SETUP ${_name} FIXTURES_REQUIRED ${_name}_clean
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        endforeach()
        foreach(_device IN LISTS _prism_texture_precision_devices)
            add_test(NAME prism_texture_filtering_raw_${_device}_16_parity
                COMMAND prism_compare_images "${_prism_texture_filtering}/raw_cpu_8.exr"
                    "${_prism_texture_filtering}/raw_${_device}_16.exr" --tolerance 0.001 --mean-tolerance 0.001)
            set_tests_properties(prism_texture_filtering_raw_${_device}_16_parity PROPERTIES
                FIXTURES_REQUIRED "prism_texture_filtering_raw_cpu_8;prism_texture_filtering_raw_${_device}_16")
        endforeach()
        foreach(_device IN LISTS _prism_texture_precision_devices)
            foreach(_case "16:present" "8:absent")
                string(REPLACE ":" ";" _parts "${_case}")
                list(GET _parts 0 _bits)
                list(GET _parts 1 _expect)
                add_test(NAME prism_texture_filtering_raw_${_device}_${_bits}_copy
                    COMMAND ${CMAKE_COMMAND} "-DDIR=${_prism_texture_filtering}/raw_cache_${_device}_${_bits}"
                        -DEXPECT=${_expect} -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/expect_wide_gpu_copy.cmake")
                set_tests_properties(prism_texture_filtering_raw_${_device}_${_bits}_copy PROPERTIES
                    FIXTURES_REQUIRED prism_texture_filtering_raw_${_device}_${_bits})
            endforeach()
        endforeach()
    endif()
    # Vulkan stores the same texels and levels of 8-bit textures from their GPU
    # copies and from the float prepared images.
    if(PRISM_ENABLE_VULKAN)
        set(_prism_vulkan_copies "${_prism_texture_filtering}/vulkan_copies")
        foreach(_enabled 1 0)
            add_test(NAME prism_vulkan_texture_copies_${_enabled}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/obj/textured.obj"
                    --camera-position 0,0,6 --camera-target 0,0,0 --width 64 --height 64 --spp 16
                    ${_prism_fixed_sampling} --seed 1 --denoise none --device vulkan
                    --output "${_prism_vulkan_copies}/${_enabled}.exr")
            set_tests_properties(prism_vulkan_texture_copies_${_enabled} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_vulkan_copies}/cache_${_enabled};PRISM_GPU_TEXTURE_COPIES=${_enabled};PRISM_VULKAN_SRGB_TEXTURES=1"
                FIXTURES_SETUP prism_vulkan_texture_copies_${_enabled}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        endforeach()
        add_test(NAME prism_vulkan_texture_copies_exact
            COMMAND prism_compare_images "${_prism_vulkan_copies}/1.exr" "${_prism_vulkan_copies}/0.exr" --exact)
        set_tests_properties(prism_vulkan_texture_copies_exact PROPERTIES
            FIXTURES_REQUIRED "prism_vulkan_texture_copies_1;prism_vulkan_texture_copies_0")
    endif()
    # Metal uploads textures from their GPU copies (the stored mip chain) and,
    # with PRISM_GPU_TEXTURE_COPIES=0, from the float prepared images: for
    # these 8-bit textures both store the same texels and levels, so the
    # images are bit-identical (16-bit sources differ: their copies stay
    # 16-bit UNORM, the float path stores half). The
    # third run starts from the second's cache, which holds no copies: it
    # uploads from the prepared images and writes the copies afterwards, which
    # its cache then shows.
    if(PRISM_ENABLE_METAL)
        set(_prism_metal_copies "${_prism_texture_filtering}/metal_copies")
        set(_prism_metal_copies_args --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/obj/textured.obj"
            --camera-position 0,0,6 --camera-target 0,0,0 --width 64 --height 64 --spp 16
            ${_prism_fixed_sampling} --seed 1 --denoise none --device metal)
        add_test(NAME prism_metal_texture_copies_clean
            COMMAND ${CMAKE_COMMAND} -E rm -rf "${_prism_metal_copies}")
        set_tests_properties(prism_metal_texture_copies_clean PROPERTIES FIXTURES_SETUP prism_metal_texture_copies_clean)
        foreach(_run "copies:copies:1" "prepared:prepared:0" "written:prepared:1")
            string(REPLACE ":" ";" _parts "${_run}")
            list(GET _parts 0 _name)
            list(GET _parts 1 _cache)
            list(GET _parts 2 _enabled)
            add_test(NAME prism_metal_texture_copies_${_name}
                COMMAND PrismRT ${_prism_metal_copies_args} --output "${_prism_metal_copies}/${_name}.exr")
            set_tests_properties(prism_metal_texture_copies_${_name} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_metal_copies}/cache_${_cache};PRISM_GPU_TEXTURE_COPIES=${_enabled}"
                FIXTURES_SETUP prism_metal_texture_copies_${_name}
                FIXTURES_REQUIRED prism_metal_texture_copies_clean
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        endforeach()
        set_tests_properties(prism_metal_texture_copies_written PROPERTIES
            FIXTURES_REQUIRED "prism_metal_texture_copies_clean;prism_metal_texture_copies_prepared")
        foreach(_name prepared written)
            add_test(NAME prism_metal_texture_copies_${_name}_exact
                COMMAND prism_compare_images "${_prism_metal_copies}/copies.exr" "${_prism_metal_copies}/${_name}.exr"
                    --exact)
            set_tests_properties(prism_metal_texture_copies_${_name}_exact PROPERTIES
                FIXTURES_REQUIRED "prism_metal_texture_copies_copies;prism_metal_texture_copies_${_name}")
        endforeach()
        add_test(NAME prism_metal_texture_copies_written_copy
            COMMAND ${CMAKE_COMMAND} "-DDIR=${_prism_metal_copies}/cache_prepared" -DEXPECT=absent
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/expect_wide_gpu_copy.cmake")
        set_tests_properties(prism_metal_texture_copies_written_copy PROPERTIES
            FIXTURES_REQUIRED prism_metal_texture_copies_written)
        # 8-bit sRGB images that are not uploaded as their copies hold them: one
        # halved, without texture streaming, by the smallest texture budget, which
        # the floats of the 8-bit sRGB dome exceed, and one of a single texel. With and without the copies
        # the same texels are stored; at precision 16 the halved image is averaged
        # from half floats or floats, within their rounding. The CPU reads all
        # images whole.
        set(_prism_srgb_codes "${_prism_texture_filtering}/srgb_codes")
        set(_prism_srgb_codes_args --scene "${_prism_srgb_codes}/srgb_codes.usda" --camera /World/Camera
            --width 64 --height 64 --spp 16 ${_prism_fixed_sampling} --seed 1 --denoise none)
        add_test(NAME prism_texture_srgb_codes_fixture
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/make_srgb_codes_fixture.py"
                "${_prism_srgb_codes}")
        add_test(NAME prism_texture_srgb_codes_clean
            COMMAND ${CMAKE_COMMAND} -E rm -rf "${_prism_srgb_codes}/cache_cpu" "${_prism_srgb_codes}/cache_copies"
                "${_prism_srgb_codes}/cache_prepared" "${_prism_srgb_codes}/cpu.exr" "${_prism_srgb_codes}/reduced.exr"
                "${_prism_srgb_codes}/reduced_prepared.exr" "${_prism_srgb_codes}/wide.exr"
                "${_prism_srgb_codes}/wide_prepared.exr")
        set_tests_properties(prism_texture_srgb_codes_fixture prism_texture_srgb_codes_clean PROPERTIES
            FIXTURES_SETUP prism_texture_srgb_codes)
        add_test(NAME prism_texture_srgb_codes_cpu_render
            COMMAND PrismRT ${_prism_srgb_codes_args} --device cpu --output "${_prism_srgb_codes}/cpu.exr")
        set_tests_properties(prism_texture_srgb_codes_cpu_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_srgb_codes}/cache_cpu"
            FIXTURES_SETUP prism_texture_srgb_codes_cpu FIXTURES_REQUIRED prism_texture_srgb_codes
            FAIL_REGULAR_EXPRESSION "magenta error material")
        foreach(_run "reduced:copies:1:8" "reduced_prepared:prepared:0:8" "wide:copies:1:16" "wide_prepared:prepared:0:16")
            string(REPLACE ":" ";" _parts "${_run}")
            list(GET _parts 0 _name)
            list(GET _parts 1 _cache)
            list(GET _parts 2 _enabled)
            list(GET _parts 3 _bits)
            add_test(NAME prism_metal_texture_copies_${_name}
                COMMAND PrismRT ${_prism_srgb_codes_args} --device metal --gpu-texture-budget-mib 64
                    --texture-streaming false --gpu-texture-precision ${_bits} --output "${_prism_srgb_codes}/${_name}.exr")
            set_tests_properties(prism_metal_texture_copies_${_name} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_srgb_codes}/cache_${_cache};PRISM_GPU_TEXTURE_COPIES=${_enabled}"
                FIXTURES_SETUP prism_metal_texture_copies_${_name} FIXTURES_REQUIRED prism_texture_srgb_codes
                PASS_REGULAR_EXPRESSION "PrismRT Metal: 1 of [0-9]+ images uploaded at reduced resolution to fit GPU memory"
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        endforeach()
        foreach(_run "reduced:0:0" "wide:0.001:0.0001")
            string(REPLACE ":" ";" _parts "${_run}")
            list(GET _parts 0 _name)
            list(GET _parts 1 _tolerance)
            list(GET _parts 2 _mean_tolerance)
            add_test(NAME prism_metal_texture_copies_${_name}_match
                COMMAND prism_compare_images "${_prism_srgb_codes}/${_name}.exr"
                    "${_prism_srgb_codes}/${_name}_prepared.exr" --tolerance ${_tolerance}
                    --mean-tolerance ${_mean_tolerance})
            set_tests_properties(prism_metal_texture_copies_${_name}_match PROPERTIES
                FIXTURES_REQUIRED "prism_metal_texture_copies_${_name};prism_metal_texture_copies_${_name}_prepared")
            add_test(NAME prism_metal_texture_copies_${_name}_parity
                COMMAND prism_compare_images "${_prism_srgb_codes}/cpu.exr" "${_prism_srgb_codes}/${_name}.exr"
                    --tolerance 0.05 --mean-tolerance 0.005)
            set_tests_properties(prism_metal_texture_copies_${_name}_parity PROPERTIES
                FIXTURES_REQUIRED "prism_texture_srgb_codes_cpu;prism_metal_texture_copies_${_name}")
        endforeach()
    endif()
endif()

# A texture cache that cannot take the prepared files (a full disk, a
# read-only folder) leaves the image unchanged: the textures stay in memory
# and one warning names the cache. prism_compare_images comes with the Hydra tests.
if(TARGET prism_compare_images)
    add_test(NAME prism_texture_cache_unwritable
        COMMAND ${CMAKE_COMMAND} -DRENDER=$<TARGET_FILE:PrismRT> -DCOMPARE=$<TARGET_FILE:prism_compare_images>
            "-DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/texture_filtering_raw.usda"
            "-DWORK=${CMAKE_BINARY_DIR}/texture_cache_unwritable"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/texture_cache_unwritable.cmake")
    set_tests_properties(prism_texture_cache_unwritable PROPERTIES ENVIRONMENT "${_prism_test_environment}"
        TIMEOUT 300)
endif()

# Texture coordinates read from a named primvar (a scene data lookup) are
# filtered like the main ones: their derivatives come from the hit's
# barycentric differentials. The stripes of the texture filtering tests on
# planes whose main texture coordinates cover 1/64 of the texture, read
# through a second set: filtered, a plane's pixels deviate by 0.0008;
# point-sampled (zero derivatives), by 0.005. USD (texture_filtering_primvar.usda): face-varying st1 through a
# UsdPrimvarReader (left, 0.476 as the UsdPreviewSurface plane above) and
# vertex st1 through a MaterialX geompropvalue (right), both loaders. glTF
# (texture_filtering/texcoord1.gltf): TEXCOORD_0 (left) and TEXCOORD_1
# (right) mapping the stripes the same way.
if(TARGET prism_hydra_render AND TARGET prism_compare_images)
    set(_prism_primvar_uv "${CMAKE_BINARY_DIR}/texture_filtering_primvar")
    prism_add_parity_fixture(NAME texture_filtering_primvar SCENE tests/hydra/fixtures/texture_filtering_primvar.usda
        WIDTH 64 HEIGHT 32 SPP 256)
    # USD texture coordinate sets (texcoord_sets.usda): MaterialX texcoord
    # index 1 and 2 read primvars:st1 (texCoord2f, face-varying) and
    # primvars:st_2 (float2 without a role, vertex) in both loaders, and the
    # same primvars read by name (texcoord_sets_reference.usda).
    prism_add_parity_fixture(NAME texcoord_sets SCENE tests/hydra/fixtures/texcoord_sets.usda
        WIDTH 64 HEIGHT 32 SPP 64)
    prism_add_parity_fixture(NAME texcoord_sets_reference SCENE tests/hydra/fixtures/texcoord_sets_reference.usda
        WIDTH 64 HEIGHT 32 SPP 64)
    # The material state's texture coordinate sets 1 and 2 render as the
    # reference, which reads the same primvars by name.
    foreach(_front IN ITEMS cli hydra)
        add_test(NAME prism_texcoord_sets_usd_${_front}_match
            COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/parity/texcoord_sets_reference/${_front}/image.exr"
                "${CMAKE_BINARY_DIR}/parity/texcoord_sets/${_front}/image.exr" --tolerance 0.01)
        set_tests_properties(prism_texcoord_sets_usd_${_front}_match PROPERTIES
            FIXTURES_REQUIRED "prism_parity_texcoord_sets;prism_parity_texcoord_sets_reference")
    endforeach()
    set(_prism_primvar_uv_images
        "cli|${prism_parity_texture_filtering_primvar_dir}/cli/image.exr|prism_parity_texture_filtering_primvar"
        "hydra|${prism_parity_texture_filtering_primvar_dir}/hydra/image.exr|prism_parity_texture_filtering_primvar")
    set(_prism_primvar_uv_gltf_args
        --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/texture_filtering/texcoord1.gltf"
        --camera-position 0,0,10 --camera-target 0,0,0 --vfov 5.72481 --width 64 --height 32 --spp 256
        --env-color 1,1,1 ${_prism_fixed_sampling} --seed 0)
    set(_prism_primvar_uv_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_primvar_uv_devices vulkan)
        add_test(NAME prism_texture_filtering_primvar_usd_vulkan_render
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/texture_filtering_primvar.usda"
                --camera /World/Camera --width 64 --height 32 --spp 256 ${_prism_fixed_sampling} --seed 0
                --device vulkan --output "${_prism_primvar_uv}/usd_vulkan.exr")
        set_tests_properties(prism_texture_filtering_primvar_usd_vulkan_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_texture_filtering_primvar_usd_vulkan
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        list(APPEND _prism_primvar_uv_images
            "usd_vulkan|${_prism_primvar_uv}/usd_vulkan.exr|prism_texture_filtering_primvar_usd_vulkan")
        add_test(NAME prism_texture_filtering_primvar_usd_vulkan_parity
            COMMAND prism_compare_images "${prism_parity_texture_filtering_primvar_dir}/cli/image.exr"
                "${_prism_primvar_uv}/usd_vulkan.exr" --tolerance 0.03 --mean-tolerance 0.01)
        set_tests_properties(prism_texture_filtering_primvar_usd_vulkan_parity PROPERTIES
            FIXTURES_REQUIRED "prism_parity_texture_filtering_primvar;prism_texture_filtering_primvar_usd_vulkan")
    endif()
    foreach(_device IN LISTS _prism_primvar_uv_devices)
        add_test(NAME prism_texture_filtering_primvar_gltf_${_device}_render
            COMMAND PrismRT ${_prism_primvar_uv_gltf_args} --device ${_device}
                --output "${_prism_primvar_uv}/gltf_${_device}.exr")
        set_tests_properties(prism_texture_filtering_primvar_gltf_${_device}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_texture_filtering_primvar_gltf_${_device}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        list(APPEND _prism_primvar_uv_images
            "gltf_${_device}|${_prism_primvar_uv}/gltf_${_device}.exr|prism_texture_filtering_primvar_gltf_${_device}")
    endforeach()
    # glTF texture coordinate sets (texture_filtering/texcoord_sets.gltf):
    # four planes reading the stripes through TEXCOORD_0 .. TEXCOORD_3 render
    # as the same planes all reading TEXCOORD_0 mapped the same way; a plane
    # reading another of its sets point-samples the stripes.
    set(_prism_texcoord_sets_args
        --camera-position 0,0,10 --camera-target 0,0,0 --vfov 5.72481 --width 64 --height 32 --spp 256
        --env-color 1,1,1 ${_prism_fixed_sampling} --seed 0)
    add_test(NAME prism_texcoord_sets_gltf_reference_render
        COMMAND PrismRT ${_prism_texcoord_sets_args}
            --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/texture_filtering/texcoord_sets_reference.gltf"
            --device cpu --output "${_prism_primvar_uv}/texcoord_sets_reference.exr")
    set_tests_properties(prism_texcoord_sets_gltf_reference_render PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_texcoord_sets_gltf_reference
        FAIL_REGULAR_EXPRESSION "magenta error material")
    foreach(_device IN LISTS _prism_primvar_uv_devices)
        add_test(NAME prism_texcoord_sets_gltf_${_device}_render
            COMMAND PrismRT ${_prism_texcoord_sets_args}
                --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/texture_filtering/texcoord_sets.gltf"
                --device ${_device} --output "${_prism_primvar_uv}/texcoord_sets_${_device}.exr")
        set_tests_properties(prism_texcoord_sets_gltf_${_device}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_texcoord_sets_gltf_${_device}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU;is not supported")
        add_test(NAME prism_texcoord_sets_gltf_${_device}_match
            COMMAND prism_compare_images "${_prism_primvar_uv}/texcoord_sets_reference.exr"
                "${_prism_primvar_uv}/texcoord_sets_${_device}.exr" --tolerance 0.01)
        set_tests_properties(prism_texcoord_sets_gltf_${_device}_match PROPERTIES
            FIXTURES_REQUIRED "prism_texcoord_sets_gltf_reference;prism_texcoord_sets_gltf_${_device}")
    endforeach()
    if(PRISM_ENABLE_VULKAN)
        add_test(NAME prism_texture_filtering_primvar_gltf_vulkan_parity
            COMMAND prism_compare_images "${_prism_primvar_uv}/gltf_cpu.exr"
                "${_prism_primvar_uv}/gltf_vulkan.exr" --tolerance 0.03 --mean-tolerance 0.01)
        set_tests_properties(prism_texture_filtering_primvar_gltf_vulkan_parity PROPERTIES
            FIXTURES_REQUIRED "prism_texture_filtering_primvar_gltf_cpu;prism_texture_filtering_primvar_gltf_vulkan")
    endif()
    # Each image: its left and right planes' means and smoothness.
    foreach(_image IN LISTS _prism_primvar_uv_images)
        string(REPLACE "|" ";" _parts "${_image}")
        list(GET _parts 0 _name)
        list(GET _parts 1 _path)
        list(GET _parts 2 _fixture)
        set(_left_mean 0.5)
        if(NOT _name MATCHES "^gltf")
            set(_left_mean 0.476)
        endif()
        foreach(_case "left:2,2,30,30:${_left_mean}" "right:34,2,62,30:0.5")
            string(REPLACE ":" ";" _case_parts "${_case}")
            list(GET _case_parts 0 _side)
            list(GET _case_parts 1 _crop)
            string(REPLACE "," ";" _crop "${_crop}")
            list(GET _case_parts 2 _mean)
            add_test(NAME prism_texture_filtering_primvar_${_name}_${_side}
                COMMAND prism_compare_images "${_path}"
                    --expect-mean ${_mean} --mean-tolerance 0.01 --max-deviation 0.002 --crop ${_crop})
            set_tests_properties(prism_texture_filtering_primvar_${_name}_${_side} PROPERTIES
                FIXTURES_REQUIRED ${_fixture})
        endforeach()
    endforeach()
endif()

# Two materials that differ only in the primvar name their geompropvalue reads
# (tests/hydra/fixtures/primvar_names.usda): both loaders agree, and on the GPU
# each material reads its own primvar.
if(TARGET prism_hydra_render AND TARGET prism_compare_images)
    prism_add_parity_fixture(NAME primvar_names SCENE tests/hydra/fixtures/primvar_names.usda
        WIDTH 64 HEIGHT 32 SPP 16)
    if(PRISM_ENABLE_VULKAN)
        prism_add_parity_fixture(NAME primvar_names_vulkan SCENE tests/hydra/fixtures/primvar_names.usda
            WIDTH 64 HEIGHT 32 SPP 16 TOLERANCE 0.03 MEAN_TOLERANCE 0.01 CLI_DEVICE vulkan)
    endif()
endif()

# OpenPBR coats sharing one compiled program (tests/hydra/fixtures/
# coat_shared_program*.usda): the materials' differing values are runtime
# arguments, and the coat repairs must build their graphs from them. Each
# shared render matches the same stage with every material compiled on its
# own. In the first scene the darkening rewrite (base_metalness kept, the
# dielectric base's unit-IOR reflection pruned) is the same code, so the
# images agree to rounding; a skipped rewrite is about 6 noise floors away
# and 5% in the mean. In the second the program is compiled from an uncoated
# material: the coat layering then also runs on its runtime weight of 0,
# which samples that sphere differently (under the floor), and the kept
# coat_weight leaves the dielectric base's unit-IOR reflection unpruned (0.1%
# in the mean); a skipped layering shifts the mean by 0.5%. The same shared
# renders on Vulkan agree with the CPU's to rounding. The third scene
# (specular_shared_program*.usda) shares one program between two opaque
# dielectrics of different specular_weight and specular_ior, and compiles a
# half-transmissive one on its own: the specular layering is the same code
# either way (a skipped layering shifts the mean by about 2%). The last two
# (rough_reflection_shared_program_*.usda) share one program between an
# uncoated material, the one it is compiled from, and a rough-coated one, for
# OpenPBR and standard_surface: the kept coat weight must not let the
# rough-dielectric-reflection repair skip the coat. As in the second scene,
# the coat is sampled on its runtime weight (noise under the floor); a skipped
# repair brightens the coated sphere by 3-9% and shifts the mean by 4-9 times
# the tolerance.
if(TARGET prism_compare_images)
    set(_prism_csp "${CMAKE_BINARY_DIR}/coat_shared_program")
    file(MAKE_DIRECTORY "${_prism_csp}")
    set(_prism_csp_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_csp_devices vulkan)
    endif()
    foreach(_case "coat_shared_program|0.25|3e-4|1|2|3" "coat_shared_program_weight|1.0|2.5e-3|1|2|3"
                  "specular_shared_program|0.25|3e-4|2|1|3"
                  "rough_reflection_shared_program_openpbr|1.0|2e-4|1|1|2"
                  "rough_reflection_shared_program_standard_surface|1.0|2e-4|1|1|2")
        string(REPLACE "|" ";" _parts "${_case}")
        list(GET _parts 0 _scene)
        list(GET _parts 1 _floor)
        list(GET _parts 2 _mean)
        list(GET _parts 3 _compiled)
        list(GET _parts 4 _bindings)
        list(GET _parts 5 _separate)
        set(_shared "${_compiled} compiled \\(${_compiled} folded\\), ${_bindings} template bindings")
        set(_prefix prism_${_scene})
        foreach(_render "shared|${_scene}|1|cpu|${_shared}"
                        "shared_seed2|${_scene}|2|cpu|${_shared}"
                        "separate|${_scene}_separate|1|cpu|${_separate} compiled \\(${_separate} folded\\), 0 template bindings"
                        "shared_vulkan|${_scene}|1|vulkan|${_shared}")
            string(REPLACE "|" ";" _render_parts "${_render}")
            list(GET _render_parts 0 _name)
            list(GET _render_parts 1 _file)
            list(GET _render_parts 2 _seed)
            list(GET _render_parts 3 _device)
            list(GET _render_parts 4 _pass)
            if(NOT _device IN_LIST _prism_csp_devices)
                continue()
            endif()
            add_test(NAME ${_prefix}_render_${_name}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_file}.usda"
                    --camera /World/Camera --width 192 --height 64 --spp 256 --seed ${_seed}
                    ${_prism_fixed_sampling} --device ${_device} --output "${_prism_csp}/${_scene}_${_name}.exr")
            # The material counts show the programs are shared, or not.
            set_tests_properties(${_prefix}_render_${_name} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache;PRISM_DEVICE=${_device}"
                FIXTURES_SETUP ${_prefix}_${_name}
                PASS_REGULAR_EXPRESSION "${_pass}"
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        endforeach()
        add_test(NAME ${_prefix}_match
            COMMAND prism_compare_images "${_prism_csp}/${_scene}_separate.exr" "${_prism_csp}/${_scene}_shared.exr"
                --floor "${_prism_csp}/${_scene}_shared_seed2.exr" ${_floor} --mean-tolerance ${_mean})
        set_tests_properties(${_prefix}_match PROPERTIES
            FIXTURES_REQUIRED "${_prefix}_shared;${_prefix}_shared_seed2;${_prefix}_separate")
        if(PRISM_ENABLE_VULKAN)
            add_test(NAME ${_prefix}_vulkan_parity
                COMMAND prism_compare_images "${_prism_csp}/${_scene}_shared.exr" "${_prism_csp}/${_scene}_shared_vulkan.exr"
                    --floor "${_prism_csp}/${_scene}_shared_seed2.exr" 0.25 --mean-tolerance 3e-4)
            set_tests_properties(${_prefix}_vulkan_parity PROPERTIES
                FIXTURES_REQUIRED "${_prefix}_shared;${_prefix}_shared_seed2;${_prefix}_shared_vulkan")
        endif()
    endforeach()
endif()

# The specular-layering repair on the CPU (tests/hydra/fixtures/
# specular_layering_*.usda: OpenPBR's and standard_surface's specular layer
# over a coloured diffuse base, and both with a specular_weight 0 sphere in one
# stage). The repair brightens the diffuse base, so a render without it
# (--materialx-repairs -specular-layering) must differ from the repaired one
# by more than the same render's noise floor and the mean tolerance of the
# parity tests (the comparison fails with exit code 1; repair_effect.cmake
# fails on any other result): a change that drops or breaks the repair turns
# these tests red. The Vulkan and Metal parity tests are in
# PrismGpuTests.cmake.
if(TARGET prism_compare_images)
    set(_prism_slr "${CMAKE_BINARY_DIR}/specular_layering")
    file(MAKE_DIRECTORY "${_prism_slr}")
    foreach(_variant openpbr standard combined)
        set(_size --width 96 --height 96)
        if(_variant STREQUAL "combined")
            set(_size --width 192 --height 64)
        endif()
        set(_prefix prism_specular_layering_${_variant}_cpu)
        foreach(_render "repaired|1|" "repaired_seed2|2|" "unrepaired|1|--materialx-repairs;-specular-layering")
            string(REPLACE "|" ";" _parts "${_render}")
            list(GET _parts 0 _name)
            list(GET _parts 1 _seed)
            list(SUBLIST _parts 2 -1 _extra)
            add_test(NAME ${_prefix}_render_${_name}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/specular_layering_${_variant}.usda"
                    --camera /World/Camera ${_size} --spp 256 --seed ${_seed}
                    ${_prism_fixed_sampling} --max-sample-radiance 0 --max-indirect-radiance 0
                    --device cpu ${_extra} --output "${_prism_slr}/${_variant}_${_name}.exr")
            set_tests_properties(${_prefix}_render_${_name} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache;PRISM_DEVICE=cpu"
                FIXTURES_SETUP ${_prefix}_${_name}
                FAIL_REGULAR_EXPRESSION "magenta error material")
        endforeach()
        add_test(NAME prism_specular_layering_${_variant}_repair_effect
            COMMAND ${CMAKE_COMMAND} "-DCOMPARE=$<TARGET_FILE:prism_compare_images>"
                "-DREPAIRED=${_prism_slr}/${_variant}_repaired.exr" "-DUNREPAIRED=${_prism_slr}/${_variant}_unrepaired.exr"
                "-DFLOOR=${_prism_slr}/${_variant}_repaired_seed2.exr"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/materials/repair_effect.cmake")
        set_tests_properties(prism_specular_layering_${_variant}_repair_effect PROPERTIES
            FIXTURES_REQUIRED "${_prefix}_repaired;${_prefix}_repaired_seed2;${_prefix}_unrepaired")
    endforeach()
endif()

# Hydra's enableInteractive sets the delegate's denoise default: a batch host
# (false, as usdrecord) gets the raw colour: exactly the image of an explicit
# prism:denoise:enabled false, and the CLI's; an interactive host (true)
# gets the denoised colour. CPU device. A host's default dome lights every scene, while
# the CLI adds its own only to scenes without emitters, so the delegate's
# renders run without one.
if(TARGET prism_hydra_render AND TARGET prism_compare_images)
    set(_prism_interactive "${CMAKE_BINARY_DIR}/hydra/interactive")
    set(_prism_interactive_scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda")
    add_test(NAME prism_hydra_batch_host_render
        COMMAND prism_hydra_render "${_prism_interactive_scene}" /World/Camera "${_prism_interactive}/batch.exr"
            96 64 16 ${_prism_fixed_sampling} --seed 0 --enable-interactive false --default-dome false)
    add_test(NAME prism_hydra_batch_host_raw_render
        COMMAND prism_hydra_render "${_prism_interactive_scene}" /World/Camera "${_prism_interactive}/raw.exr"
            96 64 16 ${_prism_fixed_sampling} --seed 0 --default-dome false)
    add_test(NAME prism_hydra_batch_host_cli_render
        COMMAND PrismRT --scene "${_prism_interactive_scene}" --camera /World/Camera --width 96 --height 64
            --spp 16 ${_prism_fixed_sampling} --seed 0 --device cpu --output "${_prism_interactive}/cli.exr")
    add_test(NAME prism_hydra_interactive_host_render
        COMMAND prism_hydra_render "${_prism_interactive_scene}" /World/Camera "${_prism_interactive}/interactive.exr"
            96 64 16 ${_prism_fixed_sampling} --seed 0 --enable-interactive true --default-dome false)
    set_tests_properties(prism_hydra_batch_host_render prism_hydra_batch_host_raw_render
        prism_hydra_batch_host_cli_render PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DEVICE=cpu"
        FIXTURES_SETUP prism_hydra_batch_host)
    set_tests_properties(prism_hydra_batch_host_render PROPERTIES FAIL_REGULAR_EXPRESSION "Render stat denoises: [1-9]")
    set_tests_properties(prism_hydra_interactive_host_render PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DEVICE=cpu"
        PASS_REGULAR_EXPRESSION "Render stat denoises: [1-9]")
    add_test(NAME prism_hydra_batch_host_raw_exact
        COMMAND prism_compare_images "${_prism_interactive}/raw.exr" "${_prism_interactive}/batch.exr" --exact)
    # The CLI's image and the delegate's differ by rounding in the last bits
    # of a float; a denoise differs by far more.
    add_test(NAME prism_hydra_batch_host_cli_match
        COMMAND prism_compare_images "${_prism_interactive}/cli.exr" "${_prism_interactive}/batch.exr"
            --tolerance 0.000001 --mean-tolerance 0.000001)
    set_tests_properties(prism_hydra_batch_host_raw_exact prism_hydra_batch_host_cli_match PROPERTIES
        FIXTURES_REQUIRED prism_hydra_batch_host)
endif()

# A depth limit of 2 with MNEE and the caustic pass off is exactly the image of
# the visible and direct contributions, sample for sample, in scenes without
# cutouts (a cutout crossing takes a step of the depth but is no scattering
# event of the contributions). CPU device.
if(TARGET PrismRT AND TARGET prism_compare_images)
    set(_prism_direct_depth "${CMAKE_BINARY_DIR}/direct_depth")
    set(_prism_direct_depth_preview_parity "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/preview_parity.usda")
    set(_prism_direct_depth_cornell "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda")
    foreach(_scene preview_parity cornell)
        set(_file "${_prism_direct_depth_${_scene}}")
        set(_common --scene "${_file}" --camera /World/Camera --width 64 --height 48 --spp 8
            ${_prism_fixed_sampling} --seed 0 --device cpu --mnee off --caustic-pass off --denoise none)
        add_test(NAME prism_direct_depth_${_scene}_limit
            COMMAND PrismRT ${_common} --max-depth 2 --output "${_prism_direct_depth}/${_scene}_limit.exr")
        add_test(NAME prism_direct_depth_${_scene}_mask
            COMMAND PrismRT ${_common} --debug-contributions visible,direct
                --output "${_prism_direct_depth}/${_scene}_mask.exr")
        set_tests_properties(prism_direct_depth_${_scene}_limit prism_direct_depth_${_scene}_mask PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DEVICE=cpu"
            FIXTURES_SETUP prism_direct_depth_${_scene})
        add_test(NAME prism_direct_depth_${_scene}_exact
            COMMAND prism_compare_images "${_prism_direct_depth}/${_scene}_limit.exr"
                "${_prism_direct_depth}/${_scene}_mask.exr" --exact)
        set_tests_properties(prism_direct_depth_${_scene}_exact PROPERTIES
            FIXTURES_REQUIRED prism_direct_depth_${_scene})
    endforeach()
endif()

# UsdVol volumes (OpenVDB files): the CLI and the Hydra delegate read the
# same volume prim. The OpenVDB file is written at test time beside the
# scene (no binary in the tree).
if(PRISM_ENABLE_OPENVDB AND TARGET prism_hydra_render AND TARGET prism_compare_images)
    add_executable(prism_make_volume_fixture tests/unit/volumes/make_volume_fixture.cpp)
    target_link_libraries(prism_make_volume_fixture PRIVATE prism_openvdb)
    set(_prism_volume_fixture "${CMAKE_BINARY_DIR}/volume_fixture")
    configure_file(tests/hydra/fixtures/volume_cloud.usda.in "${_prism_volume_fixture}/volume_cloud.usda" COPYONLY)
    add_test(NAME prism_volume_usd_fixture
        COMMAND prism_make_volume_fixture "${_prism_volume_fixture}/volume_cloud.vdb")
    set_tests_properties(prism_volume_usd_fixture PROPERTIES FIXTURES_SETUP prism_volume_fixture
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${PRISM_OPENVDB_RUNTIME};PATH=path_list_prepend:${PRISM_TBB_REDIST}")

    prism_add_parity_fixture(NAME volume_usd SCENE "${_prism_volume_fixture}/volume_cloud.usda" SPP 32)
    set_tests_properties(prism_parity_volume_usd_cli prism_parity_volume_usd_hydra PROPERTIES
        FIXTURES_REQUIRED prism_volume_fixture)
    # The same volume on Metal against the CPU: the delegate on Metal, the CLI on the CPU.
    if(PRISM_ENABLE_METAL)
        prism_add_parity_fixture(NAME volume_usd_metal SCENE "${_prism_volume_fixture}/volume_cloud.usda"
            SPP 256 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 HYDRA_DEVICE metal)
        set_tests_properties(prism_parity_volume_usd_metal_cli prism_parity_volume_usd_metal_hydra PROPERTIES
            FIXTURES_REQUIRED prism_volume_fixture)
    endif()

    # The volume is in the image: the scene without it (a file that does not
    # exist) renders differently.
    prism_add_parity_fixture(NAME volume_missing_file SCENE tests/hydra/fixtures/volume_missing_file.usda SPP 32)
    add_test(NAME prism_volume_usd_differs
        COMMAND ${CMAKE_COMMAND} -DCOMPARE=$<TARGET_FILE:prism_compare_images>
            "-DREFERENCE=${prism_parity_volume_usd_dir}/cli/image.exr"
            "-DACTUAL=${prism_parity_volume_missing_file_dir}/cli/image.exr" -DTOLERANCE=0.005
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/expect_compare_failure.cmake)
    set_tests_properties(prism_volume_usd_differs PROPERTIES
        FIXTURES_REQUIRED "prism_parity_volume_usd;prism_parity_volume_missing_file")

    # Volume edits through the delegate against a new delegate of the edited stage.
    add_executable(prism_hydra_volume_edit tests/hydra/volume_edit_test.cpp)
    target_include_directories(prism_hydra_volume_edit PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_volume_edit PRIVATE usdImagingGL hd ${PXR_LIBRARIES})
    set_target_properties(prism_hydra_volume_edit PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    set(_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _devices metal)
        target_link_libraries(prism_hydra_volume_edit PRIVATE PrismRT::core)
        target_compile_definitions(prism_hydra_volume_edit PRIVATE PRISM_TEST_METAL=1)
    endif()
    foreach(_device IN LISTS _devices)
        add_test(NAME prism_hydra_volume_edit_${_device} COMMAND prism_hydra_volume_edit ${_device}
            "${_prism_volume_fixture}/volume_cloud.usda" "${_prism_volume_fixture}/volume_oracle_box.vdb")
        set_tests_properties(prism_hydra_volume_edit_${_device} PROPERTIES TIMEOUT 900
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${_device};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/volume_edit/cache_${_device}"
            FIXTURES_REQUIRED prism_volume_fixture)
    endforeach()

    # Edits of a scene with a volume: which ones build it again, and their images.
    add_test(NAME prism_hydra_volume_updates
        COMMAND prism_hydra_scene_bridge_test volume-updates "${_prism_volume_fixture}/volume_cloud.vdb")
    set_tests_properties(prism_hydra_volume_updates PROPERTIES FIXTURES_REQUIRED prism_volume_fixture
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DEVICE=cpu")

    # --strict fails on the missing file.
    add_test(NAME prism_cli_strict_volume_missing
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
            "-DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/volume_missing_file.usda"
            "-DCAMERA=--camera /World/Camera" "-DOUTPUT=${CMAKE_BINARY_DIR}/strict_volume_missing" -DSTRICT_ONLY=1
            -DEXPECT_MATERIAL=/World/Group/Cloud -DEXPECT_FILE=./no_such_file.vdb
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_strict.cmake")
    set_tests_properties(prism_cli_strict_volume_missing PROPERTIES ENVIRONMENT "${_prism_test_environment}"
        TIMEOUT 300)
    # Warnings of both front ends: a missing file, an ignored field, motion while the shutter is open.
    configure_file(tests/hydra/fixtures/volume_moving.usda.in "${_prism_volume_fixture}/volume_moving.usda" COPYONLY)
    foreach(_case "missing_file:volume_missing_file.usda:does not resolve"
                  "ignored_field:volume_cloud.usda:field 'temperature' is ignored"
                  "moving:volume_moving.usda:volume /World/Parent/Cloud moves while the shutter is open")
        string(REPLACE ":" ";" _parts "${_case}")
        list(GET _parts 0 _name)
        list(GET _parts 1 _file)
        list(GET _parts 2 _message)
        if(_name STREQUAL "missing_file")
            set(_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_file}")
        else()
            set(_scene "${_prism_volume_fixture}/${_file}")
        endif()
        set(_time)
        if(_name STREQUAL "moving")
            set(_time --time 1)
        endif()
        add_test(NAME prism_volume_usd_${_name}_cli
            COMMAND PrismRT --scene "${_scene}" --camera /World/Camera --width 8 --height 8 --spp 1 ${_time}
                --device cpu ${_prism_fixed_sampling} --output "${_prism_volume_fixture}/${_name}_cli.exr")
        add_test(NAME prism_volume_usd_${_name}_hydra
            COMMAND prism_hydra_render "${_scene}" /World/Camera "${_prism_volume_fixture}/${_name}_hydra.exr"
                8 8 1 ${_time} ${_prism_fixed_sampling})
        foreach(_frontend cli hydra)
            set_tests_properties(prism_volume_usd_${_name}_${_frontend} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                PASS_REGULAR_EXPRESSION "${_message}" FIXTURES_REQUIRED prism_volume_fixture)
        endforeach()
    endforeach()

    # The same volume under a MaterialX volume material (a chromatic density
    # multiplier, an anisotropy, an emission curve of another field), and the
    # warnings for materials that render otherwise.
    foreach(_scene IN ITEMS volume_material volume_material_warnings)
        configure_file(tests/hydra/fixtures/${_scene}.usda.in "${_prism_volume_fixture}/${_scene}.usda" COPYONLY)
    endforeach()
    prism_add_parity_fixture(NAME volume_material SCENE "${_prism_volume_fixture}/volume_material.usda" SPP 32)
    set_tests_properties(prism_parity_volume_material_cli prism_parity_volume_material_hydra PROPERTIES
        FIXTURES_REQUIRED prism_volume_fixture)
    # Each front end on the GPU against the other on the CPU.
    foreach(_device vulkan metal)
        string(TOUPPER "${_device}" _upper)
        if(PRISM_ENABLE_${_upper})
            prism_add_parity_fixture(NAME volume_material_${_device} SCENE "${_prism_volume_fixture}/volume_material.usda"
                SPP 256 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 CLI_DEVICE ${_device})
            prism_add_parity_fixture(NAME volume_material_hydra_${_device}
                SCENE "${_prism_volume_fixture}/volume_material.usda"
                SPP 256 TOLERANCE 0.05 MEAN_TOLERANCE 0.01 HYDRA_DEVICE ${_device})
            set_tests_properties(prism_parity_volume_material_${_device}_cli prism_parity_volume_material_${_device}_hydra
                prism_parity_volume_material_hydra_${_device}_cli prism_parity_volume_material_hydra_${_device}_hydra
                PROPERTIES FIXTURES_REQUIRED prism_volume_fixture)
        endif()
    endforeach()
    add_test(NAME prism_volume_material_differs
        COMMAND ${CMAKE_COMMAND} -DCOMPARE=$<TARGET_FILE:prism_compare_images>
            "-DREFERENCE=${prism_parity_volume_material_dir}/cli/image.exr"
            "-DACTUAL=${prism_parity_volume_usd_dir}/cli/image.exr" -DTOLERANCE=0.005
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/expect_compare_failure.cmake)
    set_tests_properties(prism_volume_material_differs PROPERTIES
        FIXTURES_REQUIRED "prism_parity_volume_material;prism_parity_volume_usd")
    foreach(_case "context:its volume output is for the render context 'kma' only"
                  "node:kma_pyroshader. is not in the MaterialX libraries"
                  "two_fields:more than one field"
                  "missing_field:reads field 'flame', which the volume does not have")
        string(REPLACE ":" ";" _parts "${_case}")
        list(GET _parts 0 _name)
        list(GET _parts 1 _message)
        add_test(NAME prism_volume_material_${_name}_cli
            COMMAND PrismRT --scene "${_prism_volume_fixture}/volume_material_warnings.usda" --camera /World/Camera
                --width 8 --height 8 --spp 1 --device cpu ${_prism_fixed_sampling}
                --output "${_prism_volume_fixture}/material_${_name}_cli.exr")
        add_test(NAME prism_volume_material_${_name}_hydra
            COMMAND prism_hydra_render "${_prism_volume_fixture}/volume_material_warnings.usda" /World/Camera
                "${_prism_volume_fixture}/material_${_name}_hydra.exr" 8 8 1 ${_prism_fixed_sampling})
        foreach(_frontend cli hydra)
            set_tests_properties(prism_volume_material_${_name}_${_frontend} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                PASS_REGULAR_EXPRESSION "${_message}" FIXTURES_REQUIRED prism_volume_fixture)
        endforeach()
    endforeach()

    # Units (docs/site/media_units.md): with auto media units the density is
    # an extinction per metre. The same volume in a metre stage and, scaled
    # by 100, in a centimetre stage renders the same image on both loaders
    # (the delegate through prism:materials:metersPerUnit, which
    # prism_hydra_render sets from the stage); both warn about the units.
    foreach(_units IN ITEMS cm m)
        configure_file(tests/hydra/fixtures/volume_units_${_units}.usda.in
            "${_prism_volume_fixture}/volume_units_${_units}.usda" COPYONLY)
        prism_add_parity_fixture(NAME volume_units_${_units} SCENE "${_prism_volume_fixture}/volume_units_${_units}.usda"
            SPP 32 ARGS --media-units auto)
        set_tests_properties(prism_parity_volume_units_${_units}_cli prism_parity_volume_units_${_units}_hydra
            PROPERTIES FIXTURES_REQUIRED prism_volume_fixture)
    endforeach()
    add_test(NAME prism_volume_units_cm_m_match
        COMMAND prism_compare_images "${prism_parity_volume_units_m_dir}/cli/image.exr"
            "${prism_parity_volume_units_cm_dir}/cli/image.exr" --tolerance 0.005 --mean-tolerance 0.005)
    set_tests_properties(prism_volume_units_cm_m_match PROPERTIES
        FIXTURES_REQUIRED "prism_parity_volume_units_cm;prism_parity_volume_units_m")
    set(_scene "${_prism_volume_fixture}/volume_units_cm.usda")
    add_test(NAME prism_volume_units_warning_cli
        COMMAND PrismRT --scene "${_scene}" --camera /World/Camera --width 8 --height 8 --spp 1 --device cpu
            ${_prism_fixed_sampling} --media-units auto --output "${_prism_volume_fixture}/units_warning_cli.exr")
    add_test(NAME prism_volume_units_warning_hydra
        COMMAND prism_hydra_render "${_scene}" /World/Camera "${_prism_volume_fixture}/units_warning_hydra.exr"
            8 8 1 ${_prism_fixed_sampling} --media-units auto)
    foreach(_frontend cli hydra)
        set_tests_properties(prism_volume_units_warning_${_frontend} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
            PASS_REGULAR_EXPRESSION "volumes and 0\\.01 metres per scene unit" FIXTURES_REQUIRED prism_volume_fixture)
    endforeach()

    # Oracles for the volume tracking, to be rendered on every device that
    # renders volumes against CPU references (fixed samples, a noise floor):
    # a box of constant density from a .vdb against the same medium as a
    # homogeneous medium behind an index-matched boundary; the box inside an
    # index-matched absorbing medium against one medium with both
    # coefficients; the box inside smooth glass against the glass holding
    # the medium. The scenes sit beside the .vdb files.
    add_test(NAME prism_volume_box_fixture
        COMMAND prism_make_volume_fixture "${_prism_volume_fixture}/volume_oracle_box.vdb" --box)
    add_test(NAME prism_volume_box_inside_fixture
        COMMAND prism_make_volume_fixture "${_prism_volume_fixture}/volume_oracle_box_inside.vdb" --box-inside)
    set_tests_properties(prism_volume_box_fixture prism_volume_box_inside_fixture PROPERTIES
        FIXTURES_SETUP prism_volume_fixture
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${PRISM_OPENVDB_RUNTIME};PATH=path_list_prepend:${PRISM_TBB_REDIST}")
    configure_file(tests/hydra/fixtures/volume_oracle_lights.usda "${_prism_volume_fixture}/volume_oracle_lights.usda"
        COPYONLY)
    foreach(_scene box medium in_medium medium_mixed in_glass medium_glass)
        configure_file(tests/hydra/fixtures/volume_oracle_${_scene}.usda.in
            "${_prism_volume_fixture}/volume_oracle_${_scene}.usda" COPYONLY)
    endforeach()
    set(_prism_volume_oracle_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_volume_oracle_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_volume_oracle_devices metal)
    endif()
    set(_prism_volume_oracle_dir "${CMAKE_BINARY_DIR}/volume_oracle")
    # <case>:<volume scene>:<reference scene>:<samples>:<noise floor fraction>:<mean tolerance>. The
    # floor is the reference's own noise; inside the absorbing medium the volume has no next-event
    # estimation (phase sampling finds the light) and is that much noisier than its reference. Behind
    # glass a rare path of a very large weight can outweigh the mean tolerance, so contributions are
    # clamped alike in all three renders, far above the lamp's radiance (20).
    foreach(_case "box:box:medium:256:1.5:0.01" "in_medium:in_medium:medium_mixed:2048:12:0.01"
                  "in_glass:in_glass:medium_glass:2048:1.5:0.01")
        string(REPLACE ":" ";" _parts "${_case}")
        list(GET _parts 0 _name)
        list(GET _parts 1 _volume)
        list(GET _parts 2 _reference)
        list(GET _parts 3 _spp)
        list(GET _parts 4 _fraction)
        list(GET _parts 5 _mean)
        set(_renders "reference_1:${_reference}:cpu:1" "reference_2:${_reference}:cpu:2")
        set(_clamps "")
        if(_name STREQUAL "in_glass")
            set(_clamps --max-direct-radiance 500 --max-indirect-radiance 500)
        endif()
        foreach(_device IN LISTS _prism_volume_oracle_devices)
            list(APPEND _renders "volume_${_device}:${_volume}:${_device}:1")
        endforeach()
        foreach(_render IN LISTS _renders)
            string(REPLACE ":" ";" _r "${_render}")
            list(GET _r 0 _label)
            list(GET _r 1 _scene)
            list(GET _r 2 _device)
            list(GET _r 3 _seed)
            add_test(NAME prism_volume_oracle_${_name}_${_label}
                COMMAND PrismRT --scene "${_prism_volume_fixture}/volume_oracle_${_scene}.usda" --camera /World/Camera
                    --width 64 --height 64 --spp ${_spp} --seed ${_seed} ${_prism_fixed_sampling} --caustic-pass off
                    --mnee off ${_clamps} --device ${_device}
                    --output "${_prism_volume_oracle_dir}/${_name}_${_label}.exr")
            set_tests_properties(prism_volume_oracle_${_name}_${_label} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${_device}"
                FIXTURES_REQUIRED prism_volume_fixture FIXTURES_SETUP prism_volume_oracle_${_name}_${_label}
                FAIL_REGULAR_EXPRESSION "magenta error material;is not rendered;cannot render the scene on the GPU")
            if(NOT _device STREQUAL "cpu")
                set_tests_properties(prism_volume_oracle_${_name}_${_label} PROPERTIES LABELS gpu RESOURCE_LOCK gpu)
            endif()
        endforeach()
        foreach(_device IN LISTS _prism_volume_oracle_devices)
            add_test(NAME prism_volume_oracle_${_name}_${_device}
                COMMAND prism_compare_images "${_prism_volume_oracle_dir}/${_name}_reference_1.exr"
                    "${_prism_volume_oracle_dir}/${_name}_volume_${_device}.exr"
                    --floor "${_prism_volume_oracle_dir}/${_name}_reference_2.exr" ${_fraction} --mean-tolerance ${_mean})
            set_tests_properties(prism_volume_oracle_${_name}_${_device} PROPERTIES FIXTURES_REQUIRED
                "prism_volume_oracle_${_name}_reference_1;prism_volume_oracle_${_name}_reference_2;prism_volume_oracle_${_name}_volume_${_device}")
        endforeach()
    endforeach()
endif()

# A build without OpenVDB skips volumes with a warning on both front ends.
if(NOT PRISM_ENABLE_OPENVDB AND TARGET prism_hydra_render)
    set(_prism_volume_off_dir "${CMAKE_BINARY_DIR}/volume_off")
    set(_prism_volume_off_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/volume_missing_file.usda")
    add_test(NAME prism_volume_off_warning_cli
        COMMAND PrismRT --scene "${_prism_volume_off_scene}" --camera /World/Camera --width 8 --height 8 --spp 1
            --device cpu ${_prism_fixed_sampling} --output "${_prism_volume_off_dir}/cli.exr")
    add_test(NAME prism_volume_off_warning_hydra
        COMMAND prism_hydra_render "${_prism_volume_off_scene}" /World/Camera "${_prism_volume_off_dir}/hydra.exr"
            8 8 1 ${_prism_fixed_sampling})
    set_tests_properties(prism_volume_off_warning_cli prism_volume_off_warning_hydra PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
        PASS_REGULAR_EXPRESSION "reads no OpenVDB files")
endif()
