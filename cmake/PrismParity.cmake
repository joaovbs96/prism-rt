# CLI-vs-Hydra parity harness (docs/hydra_internals.md, "CLI and Hydra parity").
#
# prism_add_parity_fixture(NAME <name> SCENE <usd>
#     [CAMERA /World/Camera] [WIDTH 64] [HEIGHT 64] [SPP 16]
#     [PRODUCTS <file>...]
#     [TOLERANCE 0.01] [MEAN_TOLERANCE <tolerance>]
#     [ARGS <options of both frontends>...]
#     [CLI_ARGS <PrismRT options>...] [HYDRA_ARGS <prism_hydra_render options>...]
#     [ENV <NAME=value>...]   (environment of both renders)
#     [LAYERS <file>:<layer>...]
#     [EXACT_LAYERS <file>:<layer>...] [RELABEL_LAYERS <file>:<layer>...]
#     [CLI_DEVICE cpu|vulkan|metal] [HYDRA_DEVICE cpu|vulkan|metal] [ADAPTIVE] [ALLOW_BLACK])
#
# Renders SCENE on the CPU device with the standalone CLI (PrismRT) and with
# the Hydra delegate (prism_hydra_render), then compares the two with
# prism_compare_images: normalized RMSE within TOLERANCE and relative mean
# luminance within MEAN_TOLERANCE (default: TOLERANCE). Both render a fixed
# number of samples (no adaptive sampling: _prism_fixed_sampling) with the same
# seed (0; ARGS may name another); with ADAPTIVE both keep the default adaptive
# sampling, SPP (or the scene's samples) being each pixel's maximum. Without PRODUCTS both
# render one image from CAMERA; with PRODUCTS both write the RenderProducts of
# the stage's render settings and each listed file is compared. LAYERS
# compares those layers too, within the tolerances (light AOVs); EXACT_LAYERS
# compares those layers (geometric AOVs) exactly; RELABEL_LAYERS compares id
# layers exactly up to a renumbering (prim ids: each loader numbers its prims).
# CLI_DEVICE renders the CLI's side on another device, HYDRA_DEVICE the
# delegate's (a GPU: name the fixture *_vulkan or *_metal so its tests get
# the gpu label and lock). ALLOW_BLACK: both images are black on purpose; any
# other fixture fails on them. SCENE is relative to the source directory unless absolute.
#
# Tests: prism_parity_<name>_cli, prism_parity_<name>_hydra (the CTest
# fixture prism_parity_<name>), and prism_parity_<name>_match (one image) or
# prism_parity_<name>_<file stem>_match, prism_parity_<name>_<file
# stem>_<layer>_{layer,exact,relabel} for the layers; outputs go to
# ${CMAKE_BINARY_DIR}/parity/<name>/{cli,hydra}, which is returned in
# prism_parity_<name>_dir.
# Fixtures whose scene has lights or dome lights of its own. The host's default
# dome in prism_hydra_render is applied on top of them, and the command line's
# is not added to a lit scene, so both front ends render without one.
set(_prism_lit_parity_fixtures
    animated_time animated_xform_time binding_allpurpose binding_preview camera_exposure
    caustic_bathroom caustic_mirror caustic_mirror_settings clipping_range_infinitefar
    clipping_range_inverted clipping_range_negativenear clipping_range_zeronear color_acescg color_lin_rec709
    color_output_space color_rendering_space color_rendering_space_flag
    color_rendering_space_setting colorspace_open_pbr_acescg colorspace_open_pbr_lin_rec709
    constant_coordinates cornell_box cutout_clear cutout_medium declaration_repairs default_sampling_dome_sun
    default_sampling_glass default_sampling_sss deferred_material_bindings denoise dispersion
    displacement displacement_shared_tangents displacement_subsets display_color_interpolation display_color_reader
    dome_camera_visibility dome_color_temperature dome_loose dome_noise_Horizon dome_noise_Up dome_orientation_NegZ
    dome_orientation_PosZ dome_usdz double_sided empty_face_counts env_dome exposure exposure_base
    faceted_mesh facevarying_shared_tangents facevarying_shared_tangents_auto foliage_cards
    glass_furnace gltf_thin_walled gltf_uniform_colorspace huge_face_count id_aovs ies_light
    implicit_cube implicit_shapes implicit_surfaces in_one_weekend instance_primvars instances
    light_aovs light_aovs_adaptive light_aovs_albedo light_aovs_clamped light_camera_visibility
    light_color_tags light_lobes light_lobes_diffuse light_lobes_specular lights linking
    medium_units_cm medium_units_m mesh_features_default mesh_features_proxy material_preview mnee_globe
    motion_camera motion_curves motion_deform motion_face_cuts motion_instancer motion_shadow_catcher motion_skel motion_transform motion_velocity
    mtlx_document_colorspace native_instance_bindings nested_dielectrics output_attributes
    overlapping_subsets parity pixel_filter pixel_filter_adaptive
    pixel_filter_caustic pixel_filter_denoise pixel_filter_lens pixel_filter_motion pointinstancer_in_place pointinstancer_invisible_ids pointinstancer_over_prototypes
    pointinstancer_unlisted preview_mtlx primvar_names quad_test
    rect_light_texture render_crop render_overscan render_products rough_diffuse_normal_incidence
    scene_plugin_mitsuba scene_plugin_pbrt shadow_catcher shadow_catcher_alpha shadow_catcher_product sheen_furnace sheen_materials skel_instanced skel_normals skinned_1 skinned_2 spotlight
    spotlight_area sss_fallback sss_furnace subdivision_default subdivision_face_varying subdivision_hull
    subdivision_invalid_topology subdivision_option texcoord_sets texcoord_sets_reference
    texture_filtering texture_filtering_primvar texture_size_limit texture_size_limit_none texture_size_limit_whole texture_size_limit_viewport texture_size_limit_batch
    texture_size_limit_set_live texture_size_limit_unset_live texture_size_limit_images texture_size_limit_images_none texture_size_limit_images_whole thin_film_materials transparent_background triplanar_colorspace untagged_colors_acescg
    untagged_colors_lin_rec709 untagged_colors_working_acescg untagged_tags_lin_rec709
    untagged_tags_working hydra_gpu_aovs hydra_gpu_dome_sun hydra_gpu_glass hydra_gpu_instances
    hydra_gpu_motion hydra_gpu_sss untagged_colors untagged_tags backdrop culling_instances
    culling_instances_hardware double_sided_hardware_culling dome_orientation curves_instanced
    curves_instanced_hydra curves_linking curves_hair curves_hair_furnace curves_hair_albedo
    curves_hair_cutout curves_hair_joint curves_hair_middle averaged_tangents
    volume_usd volume_material volume_material_hydra volume_missing_file volume_units_cm volume_units_m)
function(prism_add_parity_fixture)
    cmake_parse_arguments(P "ADAPTIVE;NO_DOME;ALLOW_BLACK" "NAME;SCENE;CAMERA;WIDTH;HEIGHT;SPP;TOLERANCE;MEAN_TOLERANCE;CLI_DEVICE;HYDRA_DEVICE"
        "ARGS;CLI_ARGS;HYDRA_ARGS;ENV;PRODUCTS;LAYERS;EXACT_LAYERS;RELABEL_LAYERS" ${ARGN})
    if(NOT P_NAME OR NOT P_SCENE)
        message(FATAL_ERROR "prism_add_parity_fixture needs NAME and SCENE")
    endif()
    foreach(_default IN ITEMS "CAMERA;/World/Camera" "WIDTH;64" "HEIGHT;64" "SPP;16" "TOLERANCE;0.01" "CLI_DEVICE;cpu" "HYDRA_DEVICE;cpu")
        list(GET _default 0 _key)
        list(GET _default 1 _value)
        if(NOT DEFINED P_${_key})
            set(P_${_key} "${_value}")
        endif()
    endforeach()
    if(NOT DEFINED P_MEAN_TOLERANCE)
        set(P_MEAN_TOLERANCE "${P_TOLERANCE}")
    endif()
    # NO_DOME: the scene has emissive geometry. The host's default dome in
    # prism_hydra_render lights it anyway, and the command line's does not, so
    # both front ends render without one. Scenes with lights of their own
    # (_prism_lit_parity_fixtures) get the same.
    # The GPU variants carry a device suffix and match their base name.
    string(REGEX REPLACE "_(vulkan|metal)$" "" _lit_name "${P_NAME}")
    if(P_NO_DOME OR _lit_name IN_LIST _prism_lit_parity_fixtures)
        list(APPEND P_ARGS --default-dome false)
    endif()
    set(_scene "${P_SCENE}")
    if(NOT IS_ABSOLUTE "${_scene}")
        set(_scene "${CMAKE_CURRENT_SOURCE_DIR}/${_scene}")
    endif()
    set(_dir "${CMAKE_BINARY_DIR}/parity/${P_NAME}")
    set(_sampling ${_prism_fixed_sampling})
    if(P_ADAPTIVE)
        set(_sampling)
    endif()
    set(_allow_black)
    if(P_ALLOW_BLACK)
        set(_allow_black --allow-black)
    endif()
    set(_prefix prism_parity_${P_NAME})
    if(P_PRODUCTS)
        add_test(NAME ${_prefix}_cli
            COMMAND PrismRT --scene "${_scene}" --device ${P_CLI_DEVICE} --output-dir "${_dir}/cli" ${_sampling} --seed 0 ${P_ARGS} ${P_CLI_ARGS})
        add_test(NAME ${_prefix}_hydra
            COMMAND prism_hydra_render "${_scene}" --render-settings default "${_dir}/hydra" ${_sampling} --seed 0 ${P_ARGS} ${P_HYDRA_ARGS})
        set(_outputs ${P_PRODUCTS})
    else()
        add_test(NAME ${_prefix}_cli
            COMMAND PrismRT --scene "${_scene}" --camera ${P_CAMERA} --width ${P_WIDTH} --height ${P_HEIGHT}
                --spp ${P_SPP} --device ${P_CLI_DEVICE} ${_sampling} --seed 0 ${P_ARGS} ${P_CLI_ARGS} --output "${_dir}/cli/image.exr")
        add_test(NAME ${_prefix}_hydra
            COMMAND prism_hydra_render "${_scene}" ${P_CAMERA} "${_dir}/hydra/image.exr"
                ${P_WIDTH} ${P_HEIGHT} ${P_SPP} ${_sampling} --seed 0 ${P_ARGS} ${P_HYDRA_ARGS})
        set(_outputs image.exr)
    endif()
    # The CPU device in both frontends unless CLI_DEVICE or HYDRA_DEVICE says otherwise.
    set_tests_properties(${_prefix}_hydra PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${P_HYDRA_DEVICE};${P_ENV}"
        FIXTURES_SETUP ${_prefix})
    set_tests_properties(${_prefix}_cli PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${P_CLI_DEVICE};${P_ENV}"
        FIXTURES_SETUP ${_prefix})
    list(LENGTH _outputs _count)
    foreach(_output IN LISTS _outputs)
        if(_count EQUAL 1)
            set(_test ${_prefix}_match)
        else()
            get_filename_component(_stem "${_output}" NAME_WE)
            get_filename_component(_extension "${_output}" LAST_EXT)
            string(REPLACE "." "" _extension "${_extension}")
            set(_test ${_prefix}_${_stem}_${_extension}_match)
        endif()
        add_test(NAME ${_test}
            COMMAND prism_compare_images "${_dir}/cli/${_output}" "${_dir}/hydra/${_output}"
                --tolerance ${P_TOLERANCE} --mean-tolerance ${P_MEAN_TOLERANCE} ${_allow_black})
        set_tests_properties(${_test} PROPERTIES FIXTURES_REQUIRED ${_prefix})
    endforeach()
    foreach(_compared IN LISTS P_LAYERS)
        string(REPLACE ":" ";" _parts "${_compared}")
        list(GET _parts 0 _output)
        list(GET _parts 1 _layer)
        get_filename_component(_stem "${_output}" NAME_WE)
        set(_test ${_prefix}_${_stem}_${_layer}_layer)
        add_test(NAME ${_test}
            COMMAND prism_compare_images "${_dir}/cli/${_output}" "${_dir}/hydra/${_output}"
                --layer ${_layer} --tolerance ${P_TOLERANCE} --mean-tolerance ${P_MEAN_TOLERANCE})
        set_tests_properties(${_test} PROPERTIES FIXTURES_REQUIRED ${_prefix})
    endforeach()
    foreach(_exact IN LISTS P_EXACT_LAYERS)
        string(REPLACE ":" ";" _parts "${_exact}")
        list(GET _parts 0 _output)
        list(GET _parts 1 _layer)
        get_filename_component(_stem "${_output}" NAME_WE)
        set(_test ${_prefix}_${_stem}_${_layer}_exact)
        add_test(NAME ${_test}
            COMMAND prism_compare_images "${_dir}/cli/${_output}" "${_dir}/hydra/${_output}"
                --exact --layer ${_layer})
        set_tests_properties(${_test} PROPERTIES FIXTURES_REQUIRED ${_prefix})
    endforeach()
    foreach(_relabel IN LISTS P_RELABEL_LAYERS)
        string(REPLACE ":" ";" _parts "${_relabel}")
        list(GET _parts 0 _output)
        list(GET _parts 1 _layer)
        get_filename_component(_stem "${_output}" NAME_WE)
        set(_test ${_prefix}_${_stem}_${_layer}_relabel)
        add_test(NAME ${_test}
            COMMAND prism_compare_images "${_dir}/cli/${_output}" "${_dir}/hydra/${_output}"
                --layer ${_layer} --relabel)
        set_tests_properties(${_test} PROPERTIES FIXTURES_REQUIRED ${_prefix})
    endforeach()
    set(prism_parity_${P_NAME}_dir "${_dir}" PARENT_SCOPE)
endfunction()
