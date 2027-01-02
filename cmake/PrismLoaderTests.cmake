# glTF and OBJ materials and renders (docs/gltf.md, docs/obj.md).
# Included from the top-level CMakeLists.txt, in its scope.

# glTF materials as MaterialX gltf_pbr (docs/gltf.md), with the synthetic
# fixtures of tests/gltf (tests/gltf/make_fixtures.py):
# - the converter's document for each mapped feature, its validity and MDL
#   generation (prism_gltf_material_test);
# - every fixture renders on the CPU with every material compiled (none falls
#   back to the error material), and normal maps shade like geometry rotated
#   to their normals;
# - Vulkan against the CPU device on the spheres and the textured fixture
#   (textures, texture transform, TEXCOORD_1 and COLOR_0 primvars).
if(PRISM_BUILD_HYDRA)
    set(_prism_gltf_fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/gltf")
    set(_prism_gltf "${CMAKE_BINARY_DIR}/gltf")
    file(MAKE_DIRECTORY "${_prism_gltf}")
    set(_prism_gltf_env ${_prism_test_environment} "PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache")
    add_executable(prism_gltf_material_test tests/unit/loaders/gltf_material.cpp)
    target_link_libraries(prism_gltf_material_test PRIVATE PrismRT::core)
    add_test(NAME prism_gltf_material_test COMMAND prism_gltf_material_test "${_prism_gltf_fixtures}")
    set_tests_properties(prism_gltf_material_test PROPERTIES ENVIRONMENT "${_prism_gltf_env}")
    # The loader's geometry and node handling, by rays at the committed scene
    # (tests/gltf/make_loader_fixtures.py).
    add_executable(prism_gltf_loader_test tests/unit/loaders/gltf_loader.cpp)
    target_link_libraries(prism_gltf_loader_test PRIVATE PrismRT::core)
    foreach(_section strips scenes flat_normals node_transforms tangents instancing malformed)
        add_test(NAME prism_gltf_loader_${_section}
            COMMAND prism_gltf_loader_test "${_prism_gltf_fixtures}" ${_section})
        set_tests_properties(prism_gltf_loader_${_section} PROPERTIES
            ENVIRONMENT "${_prism_gltf_env};PRISM_DEVICE=cpu" RESOURCE_LOCK prism_gltf_loader)
    endforeach()
    # KHR_lights_punctual and glTF cameras against hand-built lights and cameras.
    add_executable(prism_gltf_lights_test tests/unit/loaders/gltf_lights.cpp)
    target_link_libraries(prism_gltf_lights_test PRIVATE PrismRT::core)
    add_test(NAME prism_gltf_lights_test COMMAND prism_gltf_lights_test "${_prism_gltf_fixtures}")
    set_tests_properties(prism_gltf_lights_test PROPERTIES ENVIRONMENT "${_prism_gltf_env};PRISM_DEVICE=cpu"
        RESOURCE_LOCK prism_gltf_loader)
    # KHR_texture_basisu: ktx2_base.png on a quad as PNG (ktx2_png.gltf), as
    # KTX2 with the PNG as fallback (ktx2_basisu.gltf) and as KTX2 alone
    # (ktx2_only.gltf); ktx2_base.ktx2 is make_fixtures.py's KTX2_COMMAND.
    # With libktx the KTX2 image is preferred, renders as the PNG within its
    # block compression error, and the sRGB image read as metallic-roughness
    # data is warned about. Without it, the PNG fallback is used and a
    # KTX2-only texture is reported.
    set(_prism_ktx2_args --camera-position 0,0,2.6 --camera-target 0,0,0 --width 64 --height 64 --spp 16
        --adaptive-threshold 0 --seed 1 --denoise none --no-progress)
    if(PRISM_ENABLE_KTX)
        set(_prism_ktx2_devices cpu)
        if(PRISM_ENABLE_METAL)
            list(APPEND _prism_ktx2_devices metal)
        endif()
        if(PRISM_ENABLE_VULKAN)
            list(APPEND _prism_ktx2_devices vulkan)
        endif()
        foreach(_device IN LISTS _prism_ktx2_devices)
            foreach(_variant png basisu only)
                set(_test prism_gltf_ktx2_${_variant}_${_device}_render)
                add_test(NAME ${_test} COMMAND PrismRT --scene "${_prism_gltf_fixtures}/ktx2_${_variant}.gltf"
                    ${_prism_ktx2_args} --device ${_device} --output "${_prism_gltf}/ktx2_${_variant}_${_device}.exr")
                set_tests_properties(${_test} PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
                    FIXTURES_SETUP prism_gltf_ktx2_${_variant}_${_device}
                    FAIL_REGULAR_EXPRESSION "is not supported|cannot be read as an image|KTX2 textures are not read")
                if(NOT _variant STREQUAL "png")
                    set_tests_properties(${_test} PROPERTIES PASS_REGULAR_EXPRESSION
                        "metallicRoughnessTexture: KTX2 image [0-9]+ is sRGB but glTF reads this texture as linear data")
                endif()
            endforeach()
            add_test(NAME prism_gltf_ktx2_${_device}_parity
                COMMAND prism_compare_images "${_prism_gltf}/ktx2_png_${_device}.exr"
                    "${_prism_gltf}/ktx2_only_${_device}.exr" --tolerance 0.02 --mean-tolerance 0.01)
            set_tests_properties(prism_gltf_ktx2_${_device}_parity PROPERTIES
                FIXTURES_REQUIRED "prism_gltf_ktx2_png_${_device};prism_gltf_ktx2_only_${_device}")
            add_test(NAME prism_gltf_ktx2_preferred_${_device}_exact
                COMMAND prism_compare_images "${_prism_gltf}/ktx2_basisu_${_device}.exr"
                    "${_prism_gltf}/ktx2_only_${_device}.exr" --exact)
            set_tests_properties(prism_gltf_ktx2_preferred_${_device}_exact PROPERTIES
                FIXTURES_REQUIRED "prism_gltf_ktx2_basisu_${_device};prism_gltf_ktx2_only_${_device}")
        endforeach()
    else()
        foreach(_variant png basisu only)
            add_test(NAME prism_gltf_ktx2_${_variant}_unsupported_render
                COMMAND PrismRT --scene "${_prism_gltf_fixtures}/ktx2_${_variant}.gltf" ${_prism_ktx2_args}
                    --device cpu --output "${_prism_gltf}/ktx2_${_variant}_unsupported.exr")
            set_tests_properties(prism_gltf_ktx2_${_variant}_unsupported_render PROPERTIES
                ENVIRONMENT "${_prism_gltf_env}" FIXTURES_SETUP prism_gltf_ktx2_${_variant}_unsupported)
        endforeach()
        set_tests_properties(prism_gltf_ktx2_only_unsupported_render PROPERTIES PASS_REGULAR_EXPRESSION
            "has only a KTX2 image \\(KHR_texture_basisu\\) and this build has no KTX2 support")
        add_test(NAME prism_gltf_ktx2_fallback_unsupported_exact
            COMMAND prism_compare_images "${_prism_gltf}/ktx2_png_unsupported.exr"
                "${_prism_gltf}/ktx2_basisu_unsupported.exr" --exact)
        set_tests_properties(prism_gltf_ktx2_fallback_unsupported_exact PROPERTIES
            FIXTURES_REQUIRED "prism_gltf_ktx2_png_unsupported;prism_gltf_ktx2_basisu_unsupported")
    endif()
    # --camera NAME|INDEX on a glTF scene: the file's camera by name and by index, and as the
    # equivalent look-at camera (yfov 0.8 rad = 45.83662 degrees, aspect 1); orthographic; unknown.
    set(_prism_gltf_camera_args --scene "${_prism_gltf_fixtures}/loader_light_point.gltf" --width 32 --height 32
        --spp 16 --adaptive-threshold 0 --seed 1 --working-space lin_rec709 --device cpu)
    foreach(_variant IN ITEMS name:--camera,top index:--camera,0 lookat:--camera-position,0,0,8,--camera-target,0,0,0,--vfov,45.83662
            ortho:--camera,ortho)
        string(REGEX REPLACE ":.*$" "" _name "${_variant}")
        string(REGEX REPLACE "^[^:]*:" "" _flags "${_variant}")
        string(REPLACE "," ";" _flags "${_flags}")
        if(_name STREQUAL "lookat")
            string(REPLACE ";" "," _position "0;0;8")
            set(_flags --camera-position 0,0,8 --camera-target 0,0,0 --vfov 45.83662)
        endif()
        add_test(NAME prism_gltf_camera_${_name}_render
            COMMAND PrismRT ${_prism_gltf_camera_args} ${_flags} --output "${_prism_gltf}/camera_${_name}.exr")
        set_tests_properties(prism_gltf_camera_${_name}_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
            FIXTURES_SETUP prism_gltf_camera_${_name})
    endforeach()
    add_test(NAME prism_gltf_camera_name_equals_index
        COMMAND prism_compare_images "${_prism_gltf}/camera_name.exr" "${_prism_gltf}/camera_index.exr" --exact)
    add_test(NAME prism_gltf_camera_equals_lookat
        COMMAND prism_compare_images "${_prism_gltf}/camera_name.exr" "${_prism_gltf}/camera_lookat.exr" --tolerance 1e-3)
    add_test(NAME prism_gltf_camera_differs_when_orthographic
        COMMAND ${CMAKE_COMMAND} -DCOMPARE=$<TARGET_FILE:prism_compare_images>
            "-DREFERENCE=${_prism_gltf}/camera_name.exr" "-DACTUAL=${_prism_gltf}/camera_ortho.exr" -DTOLERANCE=0.001
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/expect_compare_failure.cmake)
    set_tests_properties(prism_gltf_camera_name_equals_index PROPERTIES
        FIXTURES_REQUIRED "prism_gltf_camera_name;prism_gltf_camera_index")
    set_tests_properties(prism_gltf_camera_equals_lookat PROPERTIES
        FIXTURES_REQUIRED "prism_gltf_camera_name;prism_gltf_camera_lookat")
    set_tests_properties(prism_gltf_camera_differs_when_orthographic PROPERTIES
        FIXTURES_REQUIRED "prism_gltf_camera_name;prism_gltf_camera_ortho")
    add_test(NAME prism_gltf_camera_unknown
        COMMAND PrismRT ${_prism_gltf_camera_args} --camera nope --output "${_prism_gltf}/camera_unknown.exr")
    set_tests_properties(prism_gltf_camera_unknown PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
        PASS_REGULAR_EXPRESSION "The glTF scene has no camera 'nope' \\(cameras: 0 'top', 1 'ortho'\\)")
    # A glTF with lights and a camera needs no --camera-position and no default dome.
    add_test(NAME prism_gltf_lights_no_default_dome
        COMMAND PrismRT ${_prism_gltf_camera_args} --camera top --spp 1 --output "${_prism_gltf}/camera_dome.exr")
    set_tests_properties(prism_gltf_lights_no_default_dome PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
        FAIL_REGULAR_EXPRESSION "the scene has no lights")
    # One mesh placed by three nodes renders as three copies of it do.
    foreach(_variant instanced duplicated)
        add_test(NAME prism_gltf_${_variant}_render
            COMMAND PrismRT --scene "${_prism_gltf_fixtures}/loader_${_variant}.gltf" --camera-position 4,1.5,12
                --camera-target 4,1.5,0 --vfov 30 --width 64 --height 32 --spp 8 --adaptive-threshold 0 --seed 1
                --env-color 1,1,1 --working-space lin_rec709 --device cpu --output "${_prism_gltf}/${_variant}.exr")
        set_tests_properties(prism_gltf_${_variant}_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
            FIXTURES_SETUP prism_gltf_${_variant})
    endforeach()
    add_test(NAME prism_gltf_instanced_equals_duplicated
        COMMAND prism_compare_images "${_prism_gltf}/instanced.exr" "${_prism_gltf}/duplicated.exr" --tolerance 1e-4)
    set_tests_properties(prism_gltf_instanced_equals_duplicated PROPERTIES
        FIXTURES_REQUIRED "prism_gltf_instanced;prism_gltf_duplicated")

    set(_prism_gltf_spheres --scene "${_prism_gltf_fixtures}/metal_rough_spheres.gltf"
        --camera-position 0,0,12 --camera-target 0,0,0 --vfov 30 --width 96 --height 48
        --env "${_prism_gltf_fixtures}/studio_env.hdr" --spp 512 --max-sample-radiance 0 --max-indirect-radiance 0)
    set(_prism_gltf_textured --scene "${_prism_gltf_fixtures}/textured.gltf"
        --camera-position 0,0,5 --camera-target 0,0,0 --vfov 35 --width 96 --height 48
        --env "${_prism_gltf_fixtures}/studio_env.hdr")
    set(_prism_gltf_no_error "magenta error material")
    add_test(NAME prism_gltf_spheres_render
        COMMAND PrismRT ${_prism_gltf_spheres} --device cpu --output "${_prism_gltf}/spheres_cpu.exr")
    set_tests_properties(prism_gltf_spheres_render PROPERTIES
        ENVIRONMENT "${_prism_gltf_env}" FIXTURES_SETUP prism_gltf_spheres_cpu
        FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error}")
    add_test(NAME prism_gltf_textured_render
        COMMAND PrismRT ${_prism_gltf_textured} --spp 64 --device cpu --output "${_prism_gltf}/textured_cpu.exr")
    set_tests_properties(prism_gltf_textured_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
        FIXTURES_SETUP prism_gltf_textured_cpu FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error}")
    # --no-cache, PRISM_CACHE=off and --clear-cache (docs/caches.md): a private
    # cache folder per run, bit-identical images with the caches on, off and
    # cleared.
    if(TARGET prism_compare_images AND Python3_EXECUTABLE)
        add_test(NAME prism_cache_cli_test
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cache/cache_cli_test.py"
                $<TARGET_FILE:PrismRT> $<TARGET_FILE:prism_compare_images> "${_prism_gltf_fixtures}"
                $<TARGET_FILE:prism_cache_helper>)
        set_tests_properties(prism_cache_cli_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" TIMEOUT 600)
        # Folders whose names have characters outside ASCII: a scene, the files
        # it reads and its images, and the caches.
        set(_prism_non_ascii "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/non_ascii_folders.py")
        add_test(NAME prism_non_ascii_scenes_test
            COMMAND "${Python3_EXECUTABLE}" "${_prism_non_ascii}" scenes $<TARGET_FILE:PrismRT>
                $<TARGET_FILE:prism_compare_images> "${CMAKE_CURRENT_SOURCE_DIR}" $<TARGET_FILE:prism_hydra_render>)
        add_test(NAME prism_non_ascii_caches_test
            COMMAND "${Python3_EXECUTABLE}" "${_prism_non_ascii}" caches $<TARGET_FILE:PrismRT>
                $<TARGET_FILE:prism_compare_images> "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(prism_non_ascii_scenes_test prism_non_ascii_caches_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" TIMEOUT 600)
        # Its second process reads entries of the first, which a trim for the
        # free-space floor may remove: the floor is out of reach.
        set_property(TEST prism_non_ascii_caches_test APPEND PROPERTY
            ENVIRONMENT "PRISM_CACHE_MIN_FREE_GB=0.001")
    endif()

    # Without the MaterialX libraries no material compiles: each one warns and
    # renders with the magenta error material. The failure is the point: the
    # run writes its image, and the CLI exits 1 (tests/unit/cli/cli_expect_failed_materials.cmake).
    add_test(NAME prism_gltf_error_material_render
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
            "-DARGS=--scene ${_prism_gltf_fixtures}/metal_rough_spheres.gltf --camera-position 0,0,12 --camera-target 0,0,0 --vfov 30 --width 48 --height 24 --spp 4 --adaptive-threshold 0 --device cpu --working-space lin_rec709 --env-color 0,0,0"
            "-DOUTPUT=${_prism_gltf}/error_material_cpu.exr"
            "-DEXPECT=material 0 '[^']*' failed to load \\(no MDL context or MaterialX libraries\\); rendering it with the magenta error material"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_expect_failed_materials.cmake")
    set_tests_properties(prism_gltf_error_material_render PROPERTIES
        ENVIRONMENT "${_prism_gltf_env};PRISM_MATERIALX_LIBRARY_PATH="
        FIXTURES_SETUP prism_gltf_error_material)
    add_test(NAME prism_gltf_error_material_test
        COMMAND prism_gltf_material_test --check-error-material "${_prism_gltf}/error_material_cpu.exr")
    set_tests_properties(prism_gltf_error_material_test PROPERTIES FIXTURES_REQUIRED prism_gltf_error_material)
    foreach(_scene features.gltf embedded.glb)
        string(REGEX REPLACE "\\..*$" "" _name "${_scene}")
        add_test(NAME prism_gltf_${_name}_render
            COMMAND PrismRT --scene "${_prism_gltf_fixtures}/${_scene}" --camera-position 0,0,14
                --camera-target 0,0,0 --vfov 30 --width 64 --height 32 --spp 4 --device cpu
                --env "${_prism_gltf_fixtures}/studio_env.hdr" --output "${_prism_gltf}/${_name}_cpu.exr")
        set_tests_properties(prism_gltf_${_name}_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
            FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error}")
    endforeach()
    # Normal maps: the V flip and tangent frame against rotated geometry.
    add_test(NAME prism_gltf_normal_map_render
        COMMAND PrismRT --scene "${_prism_gltf_fixtures}/normal_map.gltf" --camera-position 0,0,6
            --camera-target 0,0,0 --vfov 40 --width 120 --height 80 --spp 128 --max-sample-radiance 0 --max-indirect-radiance 0
            --device cpu --env "${_prism_gltf_fixtures}/studio_env.hdr" --output "${_prism_gltf}/normal_map_cpu.exr")
    set_tests_properties(prism_gltf_normal_map_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
        FIXTURES_SETUP prism_gltf_normal_map FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error}")
    add_test(NAME prism_gltf_normal_map_test
        COMMAND prism_gltf_material_test --check-normal-map "${_prism_gltf}/normal_map_cpu.exr")
    set_tests_properties(prism_gltf_normal_map_test PROPERTIES FIXTURES_REQUIRED prism_gltf_normal_map)
    # KHR_materials_volume: Beer-Lambert absorption through a closed sphere
    # (the layer DocumentLoader adds under gltf_pbr's transmission).
    set(_prism_gltf_volume --scene "${_prism_gltf_fixtures}/volume_sphere.gltf" --camera-position 0,0,6
        --camera-target 0,0,0 --vfov 30 --width 64 --height 64 --spp 64 --max-sample-radiance 0 --max-indirect-radiance 0
        --env-color 1,1,1 --working-space lin_rec709)
    set(_prism_gltf_volume_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_gltf_volume_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_gltf_volume_devices metal)
    endif()
    foreach(_device IN LISTS _prism_gltf_volume_devices)
        add_test(NAME prism_gltf_volume_${_device}_render
            COMMAND PrismRT ${_prism_gltf_volume} --device ${_device} --output "${_prism_gltf}/volume_${_device}.exr")
        set_tests_properties(prism_gltf_volume_${_device}_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
            FIXTURES_SETUP prism_gltf_volume_${_device}
            FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error};cannot render the scene on the GPU")
        add_test(NAME prism_gltf_volume_${_device}_test
            COMMAND prism_gltf_material_test --check-volume "${_prism_gltf}/volume_${_device}.exr")
        set_tests_properties(prism_gltf_volume_${_device}_test PROPERTIES FIXTURES_REQUIRED prism_gltf_volume_${_device})
    endforeach()
    # KHR_materials_volume's attenuationDistance is a world-space distance:
    # the same sphere as a half-size mesh under a node scaled by 2 absorbs the
    # same. glTF is in metres: auto media units render it bit-identical to
    # scene units.
    set(_prism_gltf_units --camera-position 0,0,6 --camera-target 0,0,0 --vfov 30 --width 64 --height 64 --spp 64
        ${_prism_fixed_sampling} --seed 0 --env-color 1,1,1 --working-space lin_rec709 --device cpu)
    foreach(_case IN ITEMS "plain;volume_sphere;scene" "scaled;volume_sphere_scaled;scene" "auto;volume_sphere;auto")
        list(GET _case 0 _name)
        list(GET _case 1 _file)
        list(GET _case 2 _units)
        add_test(NAME prism_gltf_volume_units_${_name}_render
            COMMAND PrismRT --scene "${_prism_gltf_fixtures}/${_file}.gltf" ${_prism_gltf_units} --media-units ${_units}
                --output "${_prism_gltf}/volume_units_${_name}.exr")
        set_tests_properties(prism_gltf_volume_units_${_name}_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
            FIXTURES_SETUP prism_gltf_volume_units_${_name} FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error}")
    endforeach()
    add_test(NAME prism_gltf_volume_units_scaled_test
        COMMAND prism_gltf_material_test --check-volume "${_prism_gltf}/volume_units_scaled.exr")
    set_tests_properties(prism_gltf_volume_units_scaled_test PROPERTIES
        FIXTURES_REQUIRED prism_gltf_volume_units_scaled)
    add_test(NAME prism_gltf_volume_units_scaled_match
        COMMAND prism_compare_images "${_prism_gltf}/volume_units_plain.exr" "${_prism_gltf}/volume_units_scaled.exr"
            --tolerance 0.01 --mean-tolerance 0.002)
    set_tests_properties(prism_gltf_volume_units_scaled_match PROPERTIES
        FIXTURES_REQUIRED "prism_gltf_volume_units_plain;prism_gltf_volume_units_scaled")
    add_test(NAME prism_gltf_volume_units_auto_exact
        COMMAND prism_compare_images "${_prism_gltf}/volume_units_plain.exr" "${_prism_gltf}/volume_units_auto.exr"
            --exact)
    set_tests_properties(prism_gltf_volume_units_auto_exact PROPERTIES
        FIXTURES_REQUIRED "prism_gltf_volume_units_plain;prism_gltf_volume_units_auto")
    # Transmission without KHR_materials_volume (or thicknessFactor 0) is a
    # thin wall: the stripes behind stay in place; the solid sphere refracts.
    # Without the gltf-pbr-thin-walled repair every sphere refracts.
    set(_prism_gltf_thin --scene "${_prism_gltf_fixtures}/thin_transmission.gltf" --camera-position 0,0,8
        --camera-target 0,0,0 --vfov 30 --width 160 --height 64 --spp 64 ${_prism_fixed_sampling} --seed 0
        --max-sample-radiance 0 --max-indirect-radiance 0 --env-color 0,0,0 --working-space lin_rec709)
    foreach(_device IN LISTS _prism_gltf_volume_devices)
        add_test(NAME prism_gltf_thin_${_device}_render
            COMMAND PrismRT ${_prism_gltf_thin} --device ${_device} --output "${_prism_gltf}/thin_${_device}.exr")
        set_tests_properties(prism_gltf_thin_${_device}_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
            FIXTURES_SETUP prism_gltf_thin_${_device}
            FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error};cannot render the scene on the GPU")
        add_test(NAME prism_gltf_thin_${_device}_test
            COMMAND prism_gltf_material_test --check-thin "${_prism_gltf}/thin_${_device}.exr")
        set_tests_properties(prism_gltf_thin_${_device}_test PROPERTIES FIXTURES_REQUIRED prism_gltf_thin_${_device})
    endforeach()
    # Solid glass of KHR_materials_ior 1 leaves the stripes behind it in place
    # and unattenuated (clear or attenuated); the IOR 1.5 sphere refracts them.
    # Without the gltf-pbr-unit-ior repair the IOR 1 spheres refract at 1.22.
    set(_prism_gltf_unit_ior --scene "${_prism_gltf_fixtures}/unit_ior.gltf" --camera-position 0,0,8
        --camera-target 0,0,0 --vfov 30 --width 160 --height 64 --spp 64 ${_prism_fixed_sampling} --seed 0
        --max-sample-radiance 0 --max-indirect-radiance 0 --env-color 0,0,0 --working-space lin_rec709)
    foreach(_device IN LISTS _prism_gltf_volume_devices)
        add_test(NAME prism_gltf_unit_ior_${_device}_render
            COMMAND PrismRT ${_prism_gltf_unit_ior} --device ${_device} --output "${_prism_gltf}/unit_ior_${_device}.exr")
        set_tests_properties(prism_gltf_unit_ior_${_device}_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
            FIXTURES_SETUP prism_gltf_unit_ior_${_device}
            FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error};cannot render the scene on the GPU")
        add_test(NAME prism_gltf_unit_ior_${_device}_test
            COMMAND prism_gltf_material_test --check-unit-ior "${_prism_gltf}/unit_ior_${_device}.exr")
        set_tests_properties(prism_gltf_unit_ior_${_device}_test PROPERTIES
            FIXTURES_REQUIRED prism_gltf_unit_ior_${_device})
    endforeach()
    add_test(NAME prism_gltf_unit_ior_unrepaired_render
        COMMAND PrismRT ${_prism_gltf_unit_ior} --device cpu --materialx-repairs -gltf-pbr-unit-ior
            --output "${_prism_gltf}/unit_ior_unrepaired.exr")
    set_tests_properties(prism_gltf_unit_ior_unrepaired_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
        FIXTURES_SETUP prism_gltf_unit_ior_unrepaired FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error}")
    add_test(NAME prism_gltf_unit_ior_unrepaired_test
        COMMAND prism_gltf_material_test --check-unit-ior "${_prism_gltf}/unit_ior_unrepaired.exr")
    set_tests_properties(prism_gltf_unit_ior_unrepaired_test PROPERTIES WILL_FAIL TRUE
        FIXTURES_REQUIRED prism_gltf_unit_ior_unrepaired)
    if(PRISM_ENABLE_VULKAN AND TARGET prism_compare_images)
        add_test(NAME prism_gltf_unit_ior_vulkan_parity
            COMMAND prism_compare_images "${_prism_gltf}/unit_ior_cpu.exr" "${_prism_gltf}/unit_ior_vulkan.exr"
                --tolerance 0.1 --mean-tolerance 0.02)
        set_tests_properties(prism_gltf_unit_ior_vulkan_parity PROPERTIES
            FIXTURES_REQUIRED "prism_gltf_unit_ior_cpu;prism_gltf_unit_ior_vulkan")
    endif()
    # Emission whatever the transmission factor (absent, 0, 0.001, 1: closed
    # and thin-walled surfaces), from the front and from the back of
    # double-sided emitters, and KHR_materials_unlit quads at their base colour
    # in a black and a white environment.
    set(_prism_gltf_emission_unlit --scene "${_prism_gltf_fixtures}/emission_unlit.gltf" --camera-position 0,0,8
        --camera-target 0,0,0 --vfov 30 --width 160 --height 96 --spp 16 ${_prism_fixed_sampling} --seed 0
        --max-sample-radiance 0 --max-indirect-radiance 0 --working-space lin_rec709)
    foreach(_device IN LISTS _prism_gltf_volume_devices)
        foreach(_lighting dark bright)
            if(_lighting STREQUAL "dark")
                set(_prism_env_color 0,0,0)
            else()
                set(_prism_env_color 1,1,1)
            endif()
            set(_prism_name emission_unlit_${_lighting}_${_device})
            add_test(NAME prism_gltf_${_prism_name}_render
                COMMAND PrismRT ${_prism_gltf_emission_unlit} --env-color ${_prism_env_color} --device ${_device}
                    --output "${_prism_gltf}/${_prism_name}.exr")
            set_tests_properties(prism_gltf_${_prism_name}_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
                FIXTURES_SETUP prism_gltf_${_prism_name}
                FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error};cannot render the scene on the GPU")
            add_test(NAME prism_gltf_${_prism_name}_test
                COMMAND prism_gltf_material_test --check-emission-unlit "${_prism_gltf}/${_prism_name}.exr" ${_lighting})
            set_tests_properties(prism_gltf_${_prism_name}_test PROPERTIES FIXTURES_REQUIRED prism_gltf_${_prism_name})
        endforeach()
    endforeach()
    # KHR_materials_variants: --gltf-variant picks the materials a variant maps
    # (a primitive it does not map keeps its own), and an unknown name lists
    # the file's variants.
    set(_prism_gltf_variants --scene "${_prism_gltf_fixtures}/variants.gltf" --camera-position 0,0,8
        --camera-target 0,0,0 --vfov 30 --width 160 --height 96 --spp 4 ${_prism_fixed_sampling} --seed 0
        --max-sample-radiance 0 --max-indirect-radiance 0 --env-color 0,0,0 --working-space lin_rec709 --device cpu)
    foreach(_variant default green_variant blue_variant)
        set(_prism_variant_args)
        if(NOT _variant STREQUAL "default")
            set(_prism_variant_args --gltf-variant ${_variant})
        endif()
        add_test(NAME prism_gltf_variant_${_variant}_render
            COMMAND PrismRT ${_prism_gltf_variants} ${_prism_variant_args} --output "${_prism_gltf}/variant_${_variant}.exr")
        set_tests_properties(prism_gltf_variant_${_variant}_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
            FIXTURES_SETUP prism_gltf_variant_${_variant} FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error}")
        add_test(NAME prism_gltf_variant_${_variant}_test
            COMMAND prism_gltf_material_test --check-variants "${_prism_gltf}/variant_${_variant}.exr" ${_variant})
        set_tests_properties(prism_gltf_variant_${_variant}_test PROPERTIES FIXTURES_REQUIRED prism_gltf_variant_${_variant})
    endforeach()
    add_test(NAME prism_gltf_variant_unknown
        COMMAND PrismRT ${_prism_gltf_variants} --gltf-variant nonexistent --output "${_prism_gltf}/variant_unknown.exr")
    set_tests_properties(prism_gltf_variant_unknown PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
        PASS_REGULAR_EXPRESSION "variant 'nonexistent' not found.*available variants: 'green_variant', 'blue_variant'")
    # KHR_texture_transform (scale, rotation, offset, all three, the texCoord
    # override) renders like the same quads without the extension whose UVs
    # make_fixtures.py transformed by glTF's T * R * S: diffuse quads under a
    # white dome show the texture, sampled at the same coordinates.
    set(_prism_gltf_transform --camera-position 0,0,5 --camera-target 0,0,0 --vfov 35 --width 192 --height 128
        --spp 4 ${_prism_fixed_sampling} --seed 1 --denoise none --env-color 1,1,1 --working-space lin_rec709)
    foreach(_device IN LISTS _prism_gltf_volume_devices)
        foreach(_variant texture_transform texture_transform_baked)
            add_test(NAME prism_gltf_${_variant}_${_device}_render
                COMMAND PrismRT --scene "${_prism_gltf_fixtures}/${_variant}.gltf" ${_prism_gltf_transform}
                    --device ${_device} --output "${_prism_gltf}/${_variant}_${_device}.exr")
            set_tests_properties(prism_gltf_${_variant}_${_device}_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
                FIXTURES_SETUP prism_gltf_${_variant}_${_device}
                FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error};cannot render the scene on the GPU")
        endforeach()
        if(TARGET prism_compare_images)
            # (Skipped on a CPU implementation of Vulkan, compare_hardware_vulkan.cmake: the transforms'
            # constants are folded, and lavapipe's filtered lookups, unlike bilinear ones, turn the rounding
            # of the texture coordinates into other texels.)
            if(_device STREQUAL "vulkan")
                add_test(NAME prism_gltf_texture_transform_${_device}_test
                    COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> -DCOMPARE=$<TARGET_FILE:prism_compare_images>
                        "-DREASON=its filtered texture lookups amplify rounding"
                        "-DA=${_prism_gltf}/texture_transform_${_device}.exr"
                        "-DB=${_prism_gltf}/texture_transform_baked_${_device}.exr"
                        "-DARGS=--tolerance 0.005 --mean-tolerance 1e-4"
                        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/compare_hardware_vulkan.cmake")
                set_tests_properties(prism_gltf_texture_transform_${_device}_test PROPERTIES
                    ENVIRONMENT "${_prism_gltf_env}" SKIP_REGULAR_EXPRESSION "skipped:")
            else()
                add_test(NAME prism_gltf_texture_transform_${_device}_test
                    COMMAND prism_compare_images "${_prism_gltf}/texture_transform_${_device}.exr"
                        "${_prism_gltf}/texture_transform_baked_${_device}.exr" --tolerance 0.005 --mean-tolerance 1e-4)
            endif()
            set_tests_properties(prism_gltf_texture_transform_${_device}_test PROPERTIES FIXTURES_REQUIRED
                "prism_gltf_texture_transform_${_device};prism_gltf_texture_transform_baked_${_device}")
        endif()
    endforeach()
    add_test(NAME prism_gltf_thin_unrepaired_render
        COMMAND PrismRT ${_prism_gltf_thin} --device cpu --materialx-repairs -gltf-pbr-thin-walled
            --output "${_prism_gltf}/thin_unrepaired.exr")
    set_tests_properties(prism_gltf_thin_unrepaired_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
        FIXTURES_SETUP prism_gltf_thin_unrepaired FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error}")
    add_test(NAME prism_gltf_thin_unrepaired_test
        COMMAND prism_gltf_material_test --check-thin "${_prism_gltf}/thin_unrepaired.exr")
    set_tests_properties(prism_gltf_thin_unrepaired_test PROPERTIES WILL_FAIL TRUE
        FIXTURES_REQUIRED prism_gltf_thin_unrepaired)
    # KHR_materials_dispersion: through a glass wedge (dispersion 5) the
    # black-white edge behind parts into colour, blue deviated past red; with
    # dispersion 0, or without the dispersion repair, the channels' edges
    # coincide, and the unrepaired wedge renders as the one of dispersion 0.
    set(_prism_gltf_dispersion --camera-position 0,0,12 --camera-target 0,0,0 --vfov 20 --width 192 --height 96
        --spp 64 ${_prism_fixed_sampling} --seed 0 --max-sample-radiance 0 --max-indirect-radiance 0 --env-color 0,0,0
        --working-space lin_rec709)
    foreach(_device IN LISTS _prism_gltf_volume_devices)
        add_test(NAME prism_gltf_dispersion_${_device}_render
            COMMAND PrismRT --scene "${_prism_gltf_fixtures}/dispersion_prism.gltf" ${_prism_gltf_dispersion}
                --device ${_device} --output "${_prism_gltf}/dispersion_${_device}.exr")
        set_tests_properties(prism_gltf_dispersion_${_device}_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
            FIXTURES_SETUP prism_gltf_dispersion_${_device}
            FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error};cannot render the scene on the GPU")
        add_test(NAME prism_gltf_dispersion_${_device}_test
            COMMAND prism_gltf_material_test --check-dispersion "${_prism_gltf}/dispersion_${_device}.exr" s)
        set_tests_properties(prism_gltf_dispersion_${_device}_test PROPERTIES
            FIXTURES_REQUIRED prism_gltf_dispersion_${_device})
    endforeach()
    add_test(NAME prism_gltf_dispersion_zero_render
        COMMAND PrismRT --scene "${_prism_gltf_fixtures}/dispersion_prism_zero.gltf" ${_prism_gltf_dispersion}
            --device cpu --output "${_prism_gltf}/dispersion_zero.exr")
    add_test(NAME prism_gltf_dispersion_unrepaired_render
        COMMAND PrismRT --scene "${_prism_gltf_fixtures}/dispersion_prism.gltf" ${_prism_gltf_dispersion}
            --device cpu --materialx-repairs -dispersion --output "${_prism_gltf}/dispersion_unrepaired.exr")
    foreach(_variant zero unrepaired)
        set_tests_properties(prism_gltf_dispersion_${_variant}_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
            FIXTURES_SETUP prism_gltf_dispersion_${_variant} FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error}")
        add_test(NAME prism_gltf_dispersion_${_variant}_test
            COMMAND prism_gltf_material_test --check-dispersion "${_prism_gltf}/dispersion_${_variant}.exr" n)
        set_tests_properties(prism_gltf_dispersion_${_variant}_test PROPERTIES
            FIXTURES_REQUIRED prism_gltf_dispersion_${_variant})
    endforeach()
    if(TARGET prism_compare_images)
        add_test(NAME prism_gltf_dispersion_unrepaired_exact
            COMMAND prism_compare_images "${_prism_gltf}/dispersion_unrepaired.exr" "${_prism_gltf}/dispersion_zero.exr"
                --exact)
        set_tests_properties(prism_gltf_dispersion_unrepaired_exact PROPERTIES
            FIXTURES_REQUIRED "prism_gltf_dispersion_zero;prism_gltf_dispersion_unrepaired")
    endif()
    foreach(_gpu vulkan metal)
        string(TOUPPER "${_gpu}" _GPU)
        if(PRISM_ENABLE_${_GPU} AND TARGET prism_compare_images)
            add_test(NAME prism_gltf_dispersion_${_gpu}_parity
                COMMAND prism_compare_images "${_prism_gltf}/dispersion_cpu.exr" "${_prism_gltf}/dispersion_${_gpu}.exr"
                    --tolerance 0.1 --mean-tolerance 0.02)
            set_tests_properties(prism_gltf_dispersion_${_gpu}_parity PROPERTIES
                FIXTURES_REQUIRED "prism_gltf_dispersion_cpu;prism_gltf_dispersion_${_gpu}")
        endif()
    endforeach()
    if(PRISM_ENABLE_VULKAN AND TARGET prism_compare_images)
        add_test(NAME prism_gltf_thin_vulkan_parity
            COMMAND prism_compare_images "${_prism_gltf}/thin_cpu.exr" "${_prism_gltf}/thin_vulkan.exr"
                --tolerance 0.1 --mean-tolerance 0.02)
        set_tests_properties(prism_gltf_thin_vulkan_parity PROPERTIES
            FIXTURES_REQUIRED "prism_gltf_thin_cpu;prism_gltf_thin_vulkan")
    endif()
    if(PRISM_ENABLE_METAL AND TARGET prism_compare_images)
        add_test(NAME prism_gltf_thin_metal_parity
            COMMAND prism_compare_images "${_prism_gltf}/thin_cpu.exr" "${_prism_gltf}/thin_metal.exr"
                --tolerance 0.1 --mean-tolerance 0.02)
        set_tests_properties(prism_gltf_thin_metal_parity PROPERTIES
            FIXTURES_REQUIRED "prism_gltf_thin_cpu;prism_gltf_thin_metal")
    endif()
    if(TARGET prism_compare_images)
        if(PRISM_ENABLE_VULKAN)
            add_test(NAME prism_gltf_spheres_vulkan_render
                COMMAND PrismRT ${_prism_gltf_spheres} --device vulkan
                    --output "${_prism_gltf}/spheres_vulkan.exr")
            add_test(NAME prism_gltf_textured_vulkan_render
                COMMAND PrismRT ${_prism_gltf_textured} --spp 64 --device vulkan
                    --output "${_prism_gltf}/textured_vulkan.exr")
            foreach(_scene spheres textured)
                set_tests_properties(prism_gltf_${_scene}_vulkan_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
                    FIXTURES_SETUP prism_gltf_${_scene}_vulkan
                    FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error};cannot render the scene on the GPU")
            endforeach()
            add_test(NAME prism_gltf_spheres_vulkan_parity
                COMMAND prism_compare_images "${_prism_gltf}/spheres_cpu.exr"
                    "${_prism_gltf}/spheres_vulkan.exr" --tolerance 0.1 --mean-tolerance 0.02)
            set_tests_properties(prism_gltf_spheres_vulkan_parity PROPERTIES
                FIXTURES_REQUIRED "prism_gltf_spheres_cpu;prism_gltf_spheres_vulkan")
            add_test(NAME prism_gltf_textured_vulkan_parity
                COMMAND prism_compare_images "${_prism_gltf}/textured_cpu.exr"
                    "${_prism_gltf}/textured_vulkan.exr" --tolerance 0.1 --mean-tolerance 0.02)
            set_tests_properties(prism_gltf_textured_vulkan_parity PROPERTIES
                FIXTURES_REQUIRED "prism_gltf_textured_cpu;prism_gltf_textured_vulkan")
        endif()
    endif()
    # One mesh mixing blocking and cutout (alpha MASK) materials, single- and
    # double-sided, placed as is and mirrored, back faces culled
    # (loader_cutout_mix.gltf; the loader merges both nodes into one mesh):
    # the CPU against Vulkan, and Vulkan with the mixed instance split into
    # blocking and cutout parts
    # (PRISM_VULKAN_SPLIT_CUTOUTS) against Vulkan without, within rounding: the
    # two raygen shaders differ, and the driver contracts floating-point
    # operations (multiply-add) in each as it chooses, which moves single
    # pixels by a few ulp. Compiled with DXC's -Gis (no contraction), the images
    # are bit-identical.
    set(_prism_gltf_cutout_mix --scene "${_prism_gltf_fixtures}/loader_cutout_mix.gltf"
        --camera-position 0.5,2.2,6 --camera-target 0,0.8,0 --vfov 40 --width 96 --height 64 --spp 64
        --adaptive-threshold 0 --seed 1 --max-sample-radiance 0 --max-indirect-radiance 0 --env-color 0.2,0.2,0.2 --working-space lin_rec709
        --honor-double-sided true --denoise none)
    add_test(NAME prism_gltf_cutout_mix_render
        COMMAND PrismRT ${_prism_gltf_cutout_mix} --device cpu --output "${_prism_gltf}/cutout_mix_cpu.exr")
    set_tests_properties(prism_gltf_cutout_mix_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
        FIXTURES_SETUP prism_gltf_cutout_mix_cpu FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error}")
    if(TARGET prism_compare_images AND PRISM_ENABLE_VULKAN)
        add_test(NAME prism_gltf_cutout_mix_vulkan_render
            COMMAND PrismRT ${_prism_gltf_cutout_mix} --device vulkan --output "${_prism_gltf}/cutout_mix_vulkan.exr")
        set_tests_properties(prism_gltf_cutout_mix_vulkan_render PROPERTIES ENVIRONMENT "${_prism_gltf_env}"
            FIXTURES_SETUP prism_gltf_cutout_mix_vulkan
            FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error};cannot render the scene on the GPU")
        add_test(NAME prism_gltf_cutout_mix_split_vulkan_render
            COMMAND PrismRT ${_prism_gltf_cutout_mix} --device vulkan
                --output "${_prism_gltf}/cutout_mix_split_vulkan.exr")
        set_tests_properties(prism_gltf_cutout_mix_split_vulkan_render PROPERTIES
            ENVIRONMENT "${_prism_gltf_env};PRISM_VULKAN_SPLIT_CUTOUTS=1;PRISM_VULKAN_HARDWARE_CULLING=0;PRISM_GPU_VERBOSE=1"
            FIXTURES_SETUP prism_gltf_cutout_mix_split_vulkan
            PASS_REGULAR_EXPRESSION "1 instances split into 2 top-level entries"
            FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error};cannot render the scene on the GPU")
        # (Split instances: skipped on a CPU implementation of Vulkan, compare_hardware_vulkan.cmake.)
        add_test(NAME prism_gltf_cutout_mix_split_vulkan_test
            COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> -DCOMPARE=$<TARGET_FILE:prism_compare_images>
                "-DREASON=its traversal of split instances differs"
                "-DA=${_prism_gltf}/cutout_mix_vulkan.exr" "-DB=${_prism_gltf}/cutout_mix_split_vulkan.exr"
                "-DARGS=--tolerance 1e-8 --mean-tolerance 1e-8" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/compare_hardware_vulkan.cmake")
        set_tests_properties(prism_gltf_cutout_mix_split_vulkan_test PROPERTIES
            ENVIRONMENT "${_prism_gltf_env}" SKIP_REGULAR_EXPRESSION "skipped:"
            FIXTURES_REQUIRED "prism_gltf_cutout_mix_vulkan;prism_gltf_cutout_mix_split_vulkan")
        add_test(NAME prism_gltf_cutout_mix_vulkan_parity
            COMMAND prism_compare_images "${_prism_gltf}/cutout_mix_cpu.exr"
                "${_prism_gltf}/cutout_mix_vulkan.exr" --tolerance 0.1 --mean-tolerance 0.02)
        set_tests_properties(prism_gltf_cutout_mix_vulkan_parity PROPERTIES
            FIXTURES_REQUIRED "prism_gltf_cutout_mix_cpu;prism_gltf_cutout_mix_vulkan")
        # Back faces culled by the traversal hardware
        # (PRISM_VULKAN_HARDWARE_CULLING), with and without the opacity split:
        # the same picture as the CPU's.
        foreach(_variant culling culling_split)
            set(_env "${_prism_gltf_env};PRISM_VULKAN_HARDWARE_CULLING=1;PRISM_GPU_VERBOSE=1")
            # Culling classes: the double-sided floor, the rest; with the
            # opacity split the cutout card is a third part.
            set(_expect "1 instances split into 2 top-level entries .* in hardware in 1 entries, in the shader in 0")
            if(_variant STREQUAL "culling")
                set(_env "${_env};PRISM_VULKAN_SPLIT_CUTOUTS=0")
            else()
                set(_env "${_env};PRISM_VULKAN_SPLIT_CUTOUTS=1")
                set(_expect "1 instances split into 3 top-level entries .* in hardware in 2 entries, in the shader in 0")
            endif()
            add_test(NAME prism_gltf_cutout_mix_${_variant}_vulkan_render
                COMMAND PrismRT ${_prism_gltf_cutout_mix} --device vulkan
                    --output "${_prism_gltf}/cutout_mix_${_variant}_vulkan.exr")
            set_tests_properties(prism_gltf_cutout_mix_${_variant}_vulkan_render PROPERTIES ENVIRONMENT "${_env}"
                FIXTURES_SETUP prism_gltf_cutout_mix_${_variant}_vulkan PASS_REGULAR_EXPRESSION "${_expect}"
                FAIL_REGULAR_EXPRESSION "${_prism_gltf_no_error};cannot render the scene on the GPU")
            add_test(NAME prism_gltf_cutout_mix_${_variant}_vulkan_parity
                COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> -DCOMPARE=$<TARGET_FILE:prism_compare_images>
                    "-DREASON=its traversal of split instances differs"
                    "-DA=${_prism_gltf}/cutout_mix_cpu.exr" "-DB=${_prism_gltf}/cutout_mix_${_variant}_vulkan.exr"
                    "-DARGS=--tolerance 0.1 --mean-tolerance 0.02"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/compare_hardware_vulkan.cmake")
            set_tests_properties(prism_gltf_cutout_mix_${_variant}_vulkan_parity PROPERTIES
                ENVIRONMENT "${_prism_gltf_env}" SKIP_REGULAR_EXPRESSION "skipped:"
                FIXTURES_REQUIRED "prism_gltf_cutout_mix_cpu;prism_gltf_cutout_mix_${_variant}_vulkan")
        endforeach()
    endif()
endif()

# OBJ/MTL materials as MaterialX open_pbr_surface (docs/obj.md), with the
# synthetic fixtures of tests/obj (tests/obj/make_fixtures.py):
# - the converter's document for each mapped statement, its validity and MDL
#   generation (prism_obj_material_test);
# - every fixture renders on the CPU with every material compiled, and the
#   renders show what the statements ask for: textures, cut-outs, bump and
#   normal maps (textured), Tf-tinted refraction (glass), Ke as radiance
#   (emissive);
# - Vulkan against the CPU device on the textured fixture.
if(PRISM_BUILD_HYDRA)
    set(_prism_obj_fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/obj")
    set(_prism_obj "${CMAKE_BINARY_DIR}/obj")
    file(MAKE_DIRECTORY "${_prism_obj}")
    set(_prism_obj_env ${_prism_test_environment} "PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache")
    add_executable(prism_obj_material_test tests/unit/loaders/obj_material.cpp)
    target_link_libraries(prism_obj_material_test PRIVATE PrismRT::core)
    add_test(NAME prism_obj_material_test COMMAND prism_obj_material_test "${_prism_obj_fixtures}")
    set_tests_properties(prism_obj_material_test PROPERTIES ENVIRONMENT "${_prism_obj_env}")

    set(_prism_obj_view --camera-position 0,0,6 --camera-target 0,0,0 --vfov 45 --width 96 --height 96
        ${_prism_fixed_sampling})
    set(_prism_obj_studio --env "${CMAKE_CURRENT_SOURCE_DIR}/tests/gltf/studio_env.hdr")
    # <fixture>:<spp>:<check or ->:<lighting>
    foreach(_case "textured:64:textured:studio" "pbr:16:-:studio" "glass:64:glass:white" "emissive:16:emissive:black"
                  "displaced:16:-:studio")
        string(REPLACE ":" ";" _parts "${_case}")
        list(GET _parts 0 _name)
        list(GET _parts 1 _spp)
        list(GET _parts 2 _check)
        list(GET _parts 3 _light)
        if(_light STREQUAL "studio")
            set(_lighting ${_prism_obj_studio})
        elseif(_light STREQUAL "white")
            set(_lighting --env-color 1,1,1 --working-space lin_rec709)
        else()
            set(_lighting --env-color 0,0,0 --working-space lin_rec709)
        endif()
        set(_prism_obj_${_name}_args --scene "${_prism_obj_fixtures}/${_name}.obj" ${_prism_obj_view}
            --spp ${_spp} ${_lighting})
        add_test(NAME prism_obj_${_name}_render
            COMMAND PrismRT ${_prism_obj_${_name}_args} --device cpu --output "${_prism_obj}/${_name}_cpu.exr")
        set_tests_properties(prism_obj_${_name}_render PROPERTIES ENVIRONMENT "${_prism_obj_env}"
            FIXTURES_SETUP prism_obj_${_name}_cpu
            FAIL_REGULAR_EXPRESSION "magenta error material;is not supported")
        if(_name STREQUAL "displaced")
            # MTL disp: the ridged quad is diced and displaced at load time.
            set_tests_properties(prism_obj_${_name}_render PROPERTIES
                PASS_REGULAR_EXPRESSION "displaced the faces of 1 material\\(s\\) into [0-9]+ triangles")
        endif()
        if(NOT _check STREQUAL "-")
            add_test(NAME prism_obj_${_name}_test
                COMMAND prism_obj_material_test --check-${_check} "${_prism_obj}/${_name}_cpu.exr")
            set_tests_properties(prism_obj_${_name}_test PROPERTIES FIXTURES_REQUIRED prism_obj_${_name}_cpu)
        endif()
    endforeach()
    # Indices past the end of their arrays (tinyobj only warns): the face with
    # such a vertex is skipped, such normals and texture coordinates are
    # ignored, and nothing is read out of bounds.
    add_test(NAME prism_obj_malformed_indices_render
        COMMAND PrismRT --scene "${_prism_obj_fixtures}/malformed_indices.obj" ${_prism_obj_view} --spp 1
            --device cpu --output "${_prism_obj}/malformed_indices_cpu.exr")
    set_tests_properties(prism_obj_malformed_indices_render PROPERTIES ENVIRONMENT "${_prism_obj_env}"
        PASS_REGULAR_EXPRESSION "skipped 1 triangle\\(s\\) with a vertex index out of range.*ignored 6 normal or texture coordinate index\\(es\\) out of range.*OBJ: 9 vertices, 3 triangles.*Rendered 96x96")
    if(PRISM_ENABLE_VULKAN AND TARGET prism_compare_images)
        add_test(NAME prism_obj_textured_vulkan_render
            COMMAND PrismRT ${_prism_obj_textured_args} --device vulkan --output "${_prism_obj}/textured_vulkan.exr")
        set_tests_properties(prism_obj_textured_vulkan_render PROPERTIES ENVIRONMENT "${_prism_obj_env}"
            FIXTURES_SETUP prism_obj_textured_vulkan
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        add_test(NAME prism_obj_textured_vulkan_parity
            COMMAND prism_compare_images "${_prism_obj}/textured_cpu.exr" "${_prism_obj}/textured_vulkan.exr"
                --tolerance 0.1 --mean-tolerance 0.02)
        set_tests_properties(prism_obj_textured_vulkan_parity PROPERTIES
            FIXTURES_REQUIRED "prism_obj_textured_cpu;prism_obj_textured_vulkan")
    endif()
endif()
