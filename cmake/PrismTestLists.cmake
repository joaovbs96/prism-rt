# The test name lists that cmake/PrismTestLabels.cmake labels the tests by and
# cmake/PrismRenderBatches.cmake groups render cases by. Included from the
# top-level CMakeLists.txt before the render batches are registered.

# Every test is labelled cpu or gpu. GPU tests are those that may open a render
# device (the Hydra delegate's default "auto" picks Vulkan or Metal when one
# is available), plus the comparisons whose fixtures are GPU renders, since
# CTest runs a required fixture's setup tests even when their label is
# excluded. GPU tests share RESOURCE_LOCK gpu, so `ctest -LE gpu -j N` can run
# beside GPU work and a parallel run never puts two GPU tests on the device.
# One pattern per group of tests, each matched on its own: CMake limits a
# regular expression to a few parenthesised groups.
set(_prism_gpu_test_patterns
    "^prism_hydra_(adaptive_publication_vulkan|gpu_buffer_limit_vulkan|material_plan_stats_vulkan|kernel_features_vulkan|host_(stop_latency|teardown_compiling(_cold)?|create_destroy)_vulkan|render_exercise|transparent_background_export|depth1_render|depth_change_render|setting_change_test|cutout_(medium|clear)_render|cutout_medium_test|animation_exercise(_metal_callables)?|pass_camera_test|scene_bridge_test|streaming_(cold|warm|whole)|streaming_.*_matches_.*|determinism_vulkan_(render_[ab]|test))$"
    "^prism_(gpu_shader_compile_[a-z0-9_]+|device_selection_test|cli_clean_exit_vulkan|cli_gpu_failure_vulkan|cli_gpu_kernel_failure_(vulkan|metal)|cli_gpu_size_limit_vulkan|cli_gpu_timeout_vulkan|cli_teardown_exit_vulkan)$"
    "^prism_(gltf|obj)_.*_(vulkan|metal)_(render|parity|test|exact)$"
    "^prism_parity_.*_(vulkan|metal)_(cli|hydra|match)$"
    "^prism_parity_.*_(vulkan|metal)_.*_(match|layer|exact)$"
    "^prism_scene_features_.*_vulkan$"
    "^prism_kernel_features_.*_(vulkan|metal)_(all|scene|kept|omit|match|phase_lobes)(_callables)?$"
    "^prism_kernel_programs_vulkan_[a-z_]+_(programs|link_unit|match)$"
    "^prism_hydra_light_aov_kernel_alongside_(vulkan|metal)(_callables)?$"
    "^prism_mdl_layout_parity_(vulkan|metal)_[a-z_0-9]+$"
    "^prism_metal_callables_(edit(_clear)?|light_aovs_[A-Za-z_]+)$"
    "^prism_metal_device_limits_test$"
    "^prism_(coat|specular|rough_reflection)_shared_program(_weight|_openpbr|_standard_surface)?_(render_shared_vulkan|vulkan_parity)$"
    "^prism_coat_parity_[a-z_]+_(vulkan|metal)(_render_(cpu_[12]|vulkan|metal))?$"
    "^prism_large_triangle_parity_(vulkan|metal)(_render_(cpu_[12]|vulkan|metal))?$"
    "^prism_specular_layering_[a-z_]+_(vulkan|metal)(_render_(cpu_[12]|vulkan|metal))?$"
    "^prism_aniso_parity_[a-z_]+_(vulkan|metal)(_render_(cpu_[12]|vulkan|metal))?$"
    "^prism_caustic_(parity_[a-z]+|parity_hydra|consistency)_(metal|vulkan|vulkan_callables)(_render_(cpu(_[12])?|metal|vulkan|on|off))?$"
    "^prism_link_unit_reuse_(vulkan|metal)_(clear|cold|warm|match)$"
    "^prism_dispersion_layouts_vulkan_[a-z_]+$"
    "^prism_dispersion_layouts_metal_[a-z_]+$"
    "^prism_persistent_callables_vulkan_(persistent|per_pixel|match)$"
    "^prism_dispatch_rows_vulkan_[a-z_]+$"
    "^prism_cost_profile_.*_vulkan_(off|on|match|check)$"
    "^prism_pipeline_stats_vulkan$"
    "^prism_denoise_(render|error)_(hydra_)?vulkan(_generic|_cpu)?$"
    "^prism_denoise_vulkan_.*$"
    "^prism_denoise_(render|error)_(hydra_)?metal(_cpu)?$"
    "^prism_denoise_metal_.*$"
    "^prism_light_shaping_.*_vulkan$"
    "^prism_area_lights_(mis|bsdf)_metal(_render)?$"
    "^prism_motion_.*_(vulkan|metal)_.*$"
    "^prism_textured_emitters?(_glass)?_vulkan(_reference)?_(render|parity)$"
    "^prism_textured_emitters?(_glass|_two_images)?_metal_(kernel|callables)_reference_(render|parity)$"
    "^prism_texture_mips_(vulkan_render|vulkan_parity)$"
    "^prism_texture_filtering_(primvar_)?(usd|gltf|raw)_(vulkan|metal)(_8|_16)?_(render|parity|copy|clean)$"
    "^prism_metal_texture_copies_[a-z_]+$"
    "^prism_metal_shader_path_[a-z_]+$"
    "^prism_metal_math_options_[a-z_]+$"
    "^prism_texcoord_sets_(gltf|usd|obj)_(vulkan|metal)_(render|match)$"
    "^prism_thin_walled_glass_vulkan_(render|parity)$"
    "^prism_thin_glass_shadow_(vulkan|metal)_((glass|open|varying|varying_opaque|peak|tilted)(_render)?|(tilted_)?parity)$"
    "^prism_varying_glass_culling_(vulkan|metal)_((varying|uniform)_render|match)$"
    "^prism_nested_glass_in_water_varying_(vulkan|metal)_(kernel|callables)_(render|analytic)$"
    "^prism_cutout_grazing_emitter_(vulkan|metal)_((clear|open)_render|match|parity)$"
    "^prism_mnee_(globe|ball|textured_bulb|textured_bulb_bilinear|textured_bulb_reference)_(vulkan|metal)_(kernel|callables)(_render|_parity|_repeat_render|_repeat)?$"
    "^prism_mnee_tumbling_(vulkan|metal)_(kernel|callables)(_render_(true|false))?$"
    "^prism_thin_glass_medium_(vulkan|metal)_(render|parity|(top|bottom)_(left|right))$"
    "^prism_thin_glass_matched_medium_(vulkan|metal)(_render|_parity)?$"
    "^prism_missing_texture_(vulkan|metal)_(render|parity)$"
    "^prism_nested_(glass_in_water|liquid_overlap|air_gap)_(vulkan|metal)_(kernel|callables)_(render|analytic)$"
    "^prism_mis_density_.*_(vulkan|metal)_(render|match)$"
    "^prism_hydra_material_edit(_callables)?_(vulkan|metal)$"
    "^prism_hydra_gpu_edit_equivalence_(vulkan|metal)$"
    "^prism_hydra_determinism_(vulkan|metal)_clear_[ab]$"
    "^prism_python_render_vulkan$")

# Test tiers (tools/run_ci_tests.py --tier): smoke, a fast cross-section of
# the CPU tests (the loaders, materials, Hydra, the Python package, the CLI
# and the SDK) for a quick check before the full run; slow, the CPU tests
# that take longest, for a nightly or release run. The full tier keeps the
# slow tests. Tests a smoke test requires through a fixture run with it.
# A name not registered in this configuration is skipped.
set(_prism_smoke_tests
    prism_parity_cornell_box_match prism_parity_preview_mtlx_match prism_parity_instances_match
    prism_parity_lights_match prism_parity_default_dome_match
    prism_gltf_loader_scenes prism_gltf_normal_map_test prism_gltf_variant_default_test
    prism_gltf_camera_equals_lookat prism_obj_textured_test prism_obj_glass_test
    prism_cli_startup_banner prism_cli_strict_usd_ok prism_cli_scene_formats_test
    prism_cli_unknown_setting_strict prism_cli_clean_exit_cpu prism_cli_equivalents_test
    prism_session_test prism_session_progressive_test prism_scene_incremental_test prism_scene_api_test
    prism_sdk_render_match prism_renderer_options_test prism_contract_cli prism_contract_python
    prism_material_conversion_parity prism_material_planner_test prism_material_aovs_test
    prism_mdl_texture_runtime_test prism_color_management_test prism_texture_writer_test
    prism_cache_store_test prism_usd_load_settings_test prism_denoise_test
    prism_hydra_host_working_spaces prism_hydra_host_textures prism_hydra_render_buffer_test
    prism_hydra_materials_test prism_hydra_fallback_material_test prism_hydra_edit_promotion_time_cpu
    prism_python_api prism_python_outputs prism_python_defaults prism_python_usd prism_python_parity
    prism_run_ci_tests_test prism_test_isolation_test
    prism_parity_subdivision_default_match prism_parity_displacement_match prism_parity_motion_transform_match
    prism_parity_motion_deform_match prism_parity_spotlight_match prism_parity_rect_light_texture_match
    prism_parity_nested_dielectrics_match prism_parity_cutout_medium_match prism_parity_sss_furnace_match
    prism_parity_textured_emitter_match prism_parity_gltf_thin_walled_match prism_parity_texture_filtering_match
    prism_parity_camera_exposure_match prism_parity_object_space_match
    prism_scene_features_glass_furnace_mis_render prism_scene_features_light_lobes_specular_mis_render
    prism_scene_features_dome_orientation_mis_render prism_scene_features_normal_map_silhouette_render
    prism_missing_texture_cpu_render prism_texcoord_sets_gltf_cpu_match prism_thin_glass_shadow_cpu_glass
    prism_mnee_ball_cpu prism_texture_filtering_gltf_cpu_render
    prism_cli_strict_gltf_ok prism_cli_strict_obj_ok prism_cli_profile prism_cli_data_window
    prism_hydra_host_instancers prism_hydra_host_alpha prism_hydra_progress_status prism_hydra_authored_settings_test
    prism_hydra_color_pass_through_patches prism_hydra_environment_cache_test
    prism_python_cli_equivalents prism_python_caustic_off_is_the_default
    prism_texture_runtime_conformance_test prism_mdl_argument_layout_test prism_denoise_render_cpu)
set(_prism_slow_tests
    prism_python_wheel_install_split prism_hydra_validate_script prism_hydra_validate_exports_script
    prism_denoise_reference
    prism_hydra_material_loading_test prism_specular_albedo_test prism_layer_split_exactness_test
    prism_mtlx_texture_paths prism_resolved_material_resource_readers_stress prism_cache_cli_test
    prism_contract_cli_exit prism_python_progress prism_exit_status_test prism_hydra_material_edit_cpu
    prism_coat_albedo_test prism_dielectric_albedo_test prism_cache_concurrency_test)

# Whether a test belongs to the slow tier: listed above, or a case of the BSDF
# consistency test or of the CPU edit-promotion edits.
function(prism_test_is_slow name result)
    if(name IN_LIST _prism_slow_tests OR
       (name MATCHES "^prism_bsdf_consistency_" AND NOT name STREQUAL "prism_bsdf_consistency_cases") OR
       name MATCHES "^prism_hydra_edit_promotion_edits_steps_.*_cpu$")
        set(${result} TRUE PARENT_SCOPE)
    else()
        set(${result} FALSE PARENT_SCOPE)
    endif()
endfunction()

# Whether a test name matches one of the GPU patterns.
function(prism_test_matches_gpu_pattern name result)
    foreach(_pattern IN LISTS _prism_gpu_test_patterns)
        if(name MATCHES "${_pattern}")
            set(${result} TRUE PARENT_SCOPE)
            return()
        endif()
    endforeach()
    set(${result} FALSE PARENT_SCOPE)
endfunction()

# The GPU tests among the tests registered so far, in `result`: those
# labelled gpu where they are added, those that select a GPU device through
# PRISM_DEVICE, those a GPU pattern names, and those that require a fixture a
# GPU test sets up.
function(prism_collect_gpu_tests result)
    get_property(_tests_all DIRECTORY PROPERTY TESTS)
    set(_gpu_tests "")
    foreach(_test IN LISTS _tests_all)
        # A test labelled gpu where it is added is a GPU test: it gets the lock,
        # and not the cpu label.
        get_test_property(${_test} LABELS _labels)
        if("gpu" IN_LIST _labels)
            list(APPEND _gpu_tests ${_test})
            continue()
        endif()
        # A test that selects a GPU device through PRISM_DEVICE is a GPU test
        # whether or not a pattern names it.
        get_test_property(${_test} ENVIRONMENT _environment)
        if(_environment MATCHES "(^|;)PRISM_DEVICE=(vulkan|metal|auto)(;|$)")
            list(APPEND _gpu_tests ${_test})
            continue()
        endif()
        prism_test_matches_gpu_pattern(${_test} _gpu_name)
        if(_gpu_name)
            list(APPEND _gpu_tests ${_test})
        endif()
    endforeach()
    # A test that requires a fixture a GPU test sets up is a GPU test too, whatever
    # its name: CTest would otherwise run that setup under `-LE gpu`.
    set(_gpu_changed TRUE)
    while(_gpu_changed)
        set(_gpu_changed FALSE)
        set(_gpu_fixtures "")
        foreach(_test IN LISTS _gpu_tests)
            get_test_property(${_test} FIXTURES_SETUP _setup)
            if(_setup)
                list(APPEND _gpu_fixtures ${_setup})
            endif()
        endforeach()
        foreach(_test IN LISTS _tests_all)
            if(_test IN_LIST _gpu_tests)
                continue()
            endif()
            get_test_property(${_test} FIXTURES_REQUIRED _required)
            foreach(_fixture IN LISTS _required)
                if(_fixture IN_LIST _gpu_fixtures)
                    list(APPEND _gpu_tests ${_test})
                    set(_gpu_changed TRUE)
                    break()
                endif()
            endforeach()
        endforeach()
    endwhile()
    set(${result} "${_gpu_tests}" PARENT_SCOPE)
endfunction()
