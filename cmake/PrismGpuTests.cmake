# GPU tests: kernel feature variants (Vulkan, Metal) and the GPU cost profile.
# Included from the top-level CMakeLists.txt, in its scope.

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismExternalAssets.cmake")

# Kernel features: each scene on
# Vulkan with its own kernel variant against the full kernel
# (PRISM_GPU_KERNEL_FEATURES=all,-phase_lobes). The megakernel variants are bit-identical;
# callable-layout raygen variants can round differently in the driver's
# code, so those cases carry a normalized RMSE
# tolerance instead of --exact: rounding level for opaque scenes, larger
# where glass makes paths diverge from a rounding difference. The rounding
# moves with the driver: emissive went from 2.5e-8 to 1.5e-7 with NVIDIA
# 32.0.16.2101 on identical images from the same builds, hence 5e-7.
# phase_lobes is left out of "all" and compared on its own below: a live second
# lobe in the phase function moves the megakernel's code of the one-lobe path as
# well (sss_glossy_cube differs at rounding level, in 3 of 6144 pixels, although
# no path of it has a second lobe). The rest of "all" is bit-identical.
# <name>:<scene, relative to the source directory>:<exact or tolerance>
if(PRISM_BUILD_HYDRA AND PRISM_ENABLE_VULKAN AND TARGET prism_compare_images)
    set(_prism_kf "${CMAKE_BINARY_DIR}/kernel_features")
    file(MAKE_DIRECTORY "${_prism_kf}")
    foreach(_case "emissive:tests/hydra/fixtures/emissive.usda:5e-7"
                  "textured_emitter:tests/hydra/fixtures/textured_emitter.usda:exact"
                  "textured_emitters_glass:tests/hydra/fixtures/textured_emitters_glass.usda:0.005"
                  "lights:tests/hydra/fixtures/lights.usda:exact"
                  "env_dome:tests/hydra/fixtures/env_dome.usda:exact"
                  "cutout_medium:tests/hydra/fixtures/cutout_medium.usda:exact"
                  "sss_glossy_cube:tests/hydra/fixtures/sss_glossy_cube.usda:exact"
                  "cornell:assets/scenes/CornellBox.usda:exact")
        string(REPLACE ":" ";" _parts "${_case}")
        list(GET _parts 0 _name)
        list(GET _parts 1 _scene)
        list(GET _parts 2 _check)
        set(_prefix prism_kernel_features_${_name}_vulkan)
        foreach(_variant all scene)
            set(_env "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache")
            if(_variant STREQUAL "all")
                list(APPEND _env "PRISM_GPU_KERNEL_FEATURES=all,-phase_lobes")
            endif()
            add_test(NAME ${_prefix}_${_variant}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/${_scene}" --camera /World/Camera
                    --width 96 --height 64 --spp 16 --device vulkan ${_prism_fixed_sampling} --seed 0
                    --output "${_prism_kf}/${_name}_${_variant}.exr")
            set_tests_properties(${_prefix}_${_variant} PROPERTIES ENVIRONMENT "${_env}"
                FIXTURES_SETUP ${_prefix}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        endforeach()
        # The full kernel is a long compile: room for a machine that runs other builds.
        set_tests_properties(${_prefix}_all PROPERTIES TIMEOUT 1200)
        if(_check STREQUAL "exact")
            set(_compare --exact)
        else()
            set(_compare --tolerance ${_check} --mean-tolerance ${_check})
        endif()
        if(_name STREQUAL "textured_emitter")
            # Textured: skipped on a CPU implementation of Vulkan, whose texture filtering differs
            # between the two kernels (compare_hardware_vulkan.cmake).
            string(REPLACE ";" " " _compare_text "${_compare}")
            add_test(NAME ${_prefix}_match
                COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> -DCOMPARE=$<TARGET_FILE:prism_compare_images>
                    "-DREASON=its texture filtering differs"
                    "-DA=${_prism_kf}/${_name}_all.exr" "-DB=${_prism_kf}/${_name}_scene.exr" "-DARGS=${_compare_text}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/compare_hardware_vulkan.cmake")
            set_tests_properties(${_prefix}_match PROPERTIES FIXTURES_REQUIRED ${_prefix}
                ENVIRONMENT "${_prism_test_environment}" SKIP_REGULAR_EXPRESSION "skipped:")
        else()
            add_test(NAME ${_prefix}_match
                COMMAND prism_compare_images "${_prism_kf}/${_name}_all.exr" "${_prism_kf}/${_name}_scene.exr" ${_compare})
            set_tests_properties(${_prefix}_match PROPERTIES FIXTURES_REQUIRED ${_prefix})
        endif()
    endforeach()
    # phase_lobes compiled in for a scene whose media have one lobe: the same
    # seed's paths differ only by rounding. Measured 3.4e-4 (normalized RMSE)
    # and 8e-8 (mean); two seeds of the scene's kernel differ by about 0.21 and
    # up to 8e-4, so the limits stay well inside the noise.
    set(_prefix prism_kernel_features_phase_lobes_vulkan)
    foreach(_variant phase_lobes scene)
        set(_env "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache;PRISM_VULKAN_CALLABLES=0")
        if(_variant STREQUAL "phase_lobes")
            list(APPEND _env "PRISM_GPU_KERNEL_FEATURES=phase_lobes")
        endif()
        add_test(NAME ${_prefix}_${_variant}
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/sss_glossy_cube.usda"
                --camera /World/Camera --width 96 --height 64 --spp 16 --device vulkan ${_prism_fixed_sampling}
                --seed 0 --output "${_prism_kf}/phase_lobes_${_variant}.exr")
        set_tests_properties(${_prefix}_${_variant} PROPERTIES ENVIRONMENT "${_env}"
            FIXTURES_SETUP ${_prefix}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
    endforeach()
    add_test(NAME ${_prefix}_match
        COMMAND prism_compare_images "${_prism_kf}/phase_lobes_phase_lobes.exr" "${_prism_kf}/phase_lobes_scene.exr"
            --tolerance 0.01 --mean-tolerance 0.001)
    set_tests_properties(${_prefix}_match PROPERTIES FIXTURES_REQUIRED ${_prefix})
    # The compute kernel from the programs translated alone (the default) and
    # as one link unit (PRISM_VULKAN_KERNEL_FROM_PROGRAMS=0): the same paths.
    # Light samples on textured emitters and the emission gallery build another
    # material's state while one is shaded; its resource tables must not stay
    # behind (they moved the images by 0.036 and 0.004, normalized RMSE).
    # Rounding of the two kernels' code may differ in the driver.
    foreach(_case "textured_emitters_glass:tests/hydra/fixtures/textured_emitters_glass.usda"
                  "emission_gallery:tests/gpu/fixtures/emission_gallery.usda")
        string(REPLACE ":" ";" _parts "${_case}")
        list(GET _parts 0 _name)
        list(GET _parts 1 _scene)
        set(_prefix prism_kernel_programs_vulkan_${_name})
        foreach(_variant programs link_unit)
            set(_env "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache;PRISM_VULKAN_CALLABLES=0")
            if(_variant STREQUAL "link_unit")
                list(APPEND _env "PRISM_VULKAN_KERNEL_FROM_PROGRAMS=0")
            endif()
            add_test(NAME ${_prefix}_${_variant}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/${_scene}" --camera /World/Camera
                    --width 96 --height 64 --spp 16 --device vulkan ${_prism_fixed_sampling} --seed 0
                    --output "${_prism_kf}/programs_${_name}_${_variant}.exr")
            set_tests_properties(${_prefix}_${_variant} PROPERTIES ENVIRONMENT "${_env}"
                FIXTURES_SETUP ${_prefix}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        endforeach()
        add_test(NAME ${_prefix}_match
            COMMAND prism_compare_images "${_prism_kf}/programs_${_name}_programs.exr"
                "${_prism_kf}/programs_${_name}_link_unit.exr" --tolerance 1e-6 --mean-tolerance 1e-6)
        set_tests_properties(${_prefix}_match PROPERTIES FIXTURES_REQUIRED ${_prefix})
    endforeach()
    # Dispersion compiled in for a scene without dispersive materials (the
    # wedge of dispersion 0, glass of the same network): the image of the
    # scene's own kernel, on both layouts. A dispersive wedge on both layouts
    # parts its edge into colour.
    set(_prefix prism_kernel_features_dispersion_vulkan)
    foreach(_variant all scene all_callables scene_callables)
        set(_env "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache")
        if(_variant MATCHES "^all")
            list(APPEND _env "PRISM_GPU_KERNEL_FEATURES=dispersion")
        endif()
        if(_variant MATCHES "callables$")
            list(APPEND _env "PRISM_VULKAN_CALLABLES=1")
        else()
            list(APPEND _env "PRISM_VULKAN_CALLABLES=0")
        endif()
        add_test(NAME ${_prefix}_${_variant}
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/gltf/dispersion_prism_zero.gltf"
                --camera-position 0,0,12 --camera-target 0,0,0 --vfov 20 --env-color 0,0,0
                --width 96 --height 48 --spp 16 --device vulkan ${_prism_fixed_sampling} --seed 0
                --output "${_prism_kf}/dispersion_${_variant}.exr")
        set_tests_properties(${_prefix}_${_variant} PROPERTIES ENVIRONMENT "${_env}"
            FIXTURES_SETUP ${_prefix}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
    endforeach()
    foreach(_layout "" _callables)
        add_test(NAME ${_prefix}_match${_layout}
            COMMAND prism_compare_images "${_prism_kf}/dispersion_all${_layout}.exr"
                "${_prism_kf}/dispersion_scene${_layout}.exr" --exact)
        set_tests_properties(${_prefix}_match${_layout} PROPERTIES FIXTURES_REQUIRED ${_prefix})
    endforeach()
    set(_prefix prism_dispersion_layouts_vulkan)
    foreach(_layout kernel callables)
        set(_env "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache")
        if(_layout STREQUAL "kernel")
            list(APPEND _env "PRISM_VULKAN_CALLABLES=0")
        else()
            list(APPEND _env "PRISM_VULKAN_CALLABLES=1")
        endif()
        add_test(NAME ${_prefix}_${_layout}
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/gltf/dispersion_prism.gltf"
                --camera-position 0,0,12 --camera-target 0,0,0 --vfov 20 --env-color 0,0,0 --working-space lin_rec709
                --width 192 --height 96 --spp 64 --max-sample-radiance 0 --max-indirect-radiance 0 --device vulkan ${_prism_fixed_sampling}
                --seed 0 --output "${_prism_kf}/dispersive_${_layout}.exr")
        set_tests_properties(${_prefix}_${_layout} PROPERTIES ENVIRONMENT "${_env}"
            FIXTURES_SETUP ${_prefix}_${_layout}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        add_test(NAME ${_prefix}_${_layout}_check
            COMMAND prism_gltf_material_test --check-dispersion "${_prism_kf}/dispersive_${_layout}.exr" s)
        set_tests_properties(${_prefix}_${_layout}_check PROPERTIES FIXTURES_REQUIRED ${_prefix}_${_layout})
    endforeach()
    # Media that only absorb (a glTF volume): the scene's kernel without
    # scattering random walks against the same kernel with them (the media
    # features forced in, the others as the scene has them), on both layouts.
    set(_prefix prism_kernel_features_absorbing_vulkan)
    foreach(_variant all scene all_callables scene_callables)
        set(_env "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache")
        if(_variant MATCHES "^all")
            list(APPEND _env "PRISM_GPU_KERNEL_FEATURES=medium_scattering,medium_guiding")
        endif()
        if(_variant MATCHES "callables$")
            list(APPEND _env "PRISM_VULKAN_CALLABLES=1")
        endif()
        add_test(NAME ${_prefix}_${_variant}
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/gltf/volume_sphere.gltf"
                --camera-position 0,0,6 --camera-target 0,0,0 --vfov 30 --env-color 1,1,1
                --width 64 --height 64 --spp 16 --device vulkan ${_prism_fixed_sampling} --seed 0
                --output "${_prism_kf}/absorbing_${_variant}.exr")
        set_tests_properties(${_prefix}_${_variant} PROPERTIES ENVIRONMENT "${_env}"
            FIXTURES_SETUP ${_prefix}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
    endforeach()
    foreach(_layout "" _callables)
        add_test(NAME ${_prefix}_match${_layout}
            COMMAND prism_compare_images "${_prism_kf}/absorbing_all${_layout}.exr"
                "${_prism_kf}/absorbing_scene${_layout}.exr" --exact)
        set_tests_properties(${_prefix}_match${_layout} PROPERTIES FIXTURES_REQUIRED ${_prefix})
    endforeach()
    # PRISM_GPU_OMIT_MEDIUM_GUIDING=1 (opt-in, with guiding turned off by
    # PRISM_GPU_MEDIUM_GUIDING=0): a scattering medium lit by a small light,
    # without the guiding code. The megakernel matches exactly; the callable
    # layout's raygen shader can round differently in the driver's code, hence
    # a rounding-level tolerance there.
    set(_prefix prism_kernel_features_omit_guiding_vulkan)
    foreach(_variant kept omit kept_callables omit_callables)
        set(_env "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache;PRISM_GPU_MEDIUM_GUIDING=0")
        if(_variant MATCHES "^omit")
            list(APPEND _env "PRISM_GPU_OMIT_MEDIUM_GUIDING=1")
        endif()
        if(_variant MATCHES "callables$")
            list(APPEND _env "PRISM_VULKAN_CALLABLES=1")
        endif()
        add_test(NAME ${_prefix}_${_variant}
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/sss_glossy_cube.usda"
                --camera /World/Camera --width 96 --height 64 --spp 16 --device vulkan ${_prism_fixed_sampling}
                --seed 0 --output "${_prism_kf}/omit_guiding_${_variant}.exr")
        set_tests_properties(${_prefix}_${_variant} PROPERTIES ENVIRONMENT "${_env}"
            FIXTURES_SETUP ${_prefix}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
    endforeach()
    add_test(NAME ${_prefix}_match
        COMMAND prism_compare_images "${_prism_kf}/omit_guiding_kept.exr" "${_prism_kf}/omit_guiding_omit.exr" --exact)
    add_test(NAME ${_prefix}_match_callables
        COMMAND prism_compare_images "${_prism_kf}/omit_guiding_kept_callables.exr"
            "${_prism_kf}/omit_guiding_omit_callables.exr" --tolerance 1e-6 --mean-tolerance 1e-6)
    set_tests_properties(${_prefix}_match ${_prefix}_match_callables PROPERTIES FIXTURES_REQUIRED ${_prefix})
    # Persistent threads in the callables layout (PRISM_VULKAN_PERSISTENT_THREADS=1):
    # the raygen shader takes pixels from a counter in a loop. The frame has
    # more pixels than the persistent launch has threads, so threads trace
    # several pixels each. Against the same layout with one thread per pixel:
    # the same samples of every pixel, so the residual is rounding. A raygen
    # loop the driver compiled wrongly left most pixels black with exit code 0.
    set(_prefix prism_persistent_callables_vulkan)
    foreach(_variant persistent per_pixel)
        set(_env "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache;PRISM_VULKAN_CALLABLES=1")
        if(_variant STREQUAL "persistent")
            list(APPEND _env "PRISM_VULKAN_PERSISTENT_THREADS=1")
        else()
            list(APPEND _env "PRISM_VULKAN_PERSISTENT_THREADS=0")
        endif()
        add_test(NAME ${_prefix}_${_variant}
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda" --camera /World/Camera
                --width 384 --height 384 --spp 4 --device vulkan ${_prism_fixed_sampling} --seed 0
                --output "${_prism_kf}/persistent_callables_${_variant}.exr")
        set_tests_properties(${_prefix}_${_variant} PROPERTIES ENVIRONMENT "${_env}"
            FIXTURES_SETUP ${_prefix}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
    endforeach()
    add_test(NAME ${_prefix}_match
        COMMAND prism_compare_images "${_prism_kf}/persistent_callables_per_pixel.exr"
            "${_prism_kf}/persistent_callables_persistent.exr" --tolerance 1e-6 --mean-tolerance 1e-6)
    set_tests_properties(${_prefix}_match PROPERTIES FIXTURES_REQUIRED ${_prefix})
    # Dispatches in rows: a device may allow as few as 65535 workgroups in x,
    # which a 4K image exceeds; the groups past one row then go to further
    # rows. PRISM_VULKAN_MAX_GROUP_COUNT_X=4 lowers the limit so that small
    # renders take many rows (the compute kernel, the raygen launch of the
    # callables layout, and the denoiser's passes): the same threads trace the
    # same pixels, so each image is bit-identical to the one-row dispatch.
    set(_prefix prism_dispatch_rows_vulkan)
    set(_prism_dispatch_layouts kernel callables)
    if(PRISM_ENABLE_VK_OIDN)
        list(APPEND _prism_dispatch_layouts denoise)
    endif()
    foreach(_layout IN LISTS _prism_dispatch_layouts)
        foreach(_variant rows one_row)
            set(_env "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache")
            set(_extra "")
            if(_layout STREQUAL "callables")
                list(APPEND _env "PRISM_VULKAN_CALLABLES=1")
            else()
                list(APPEND _env "PRISM_VULKAN_CALLABLES=0")
            endif()
            if(_layout STREQUAL "denoise")
                set(_extra --denoise aov)
            endif()
            if(_variant STREQUAL "rows")
                list(APPEND _env "PRISM_VULKAN_MAX_GROUP_COUNT_X=4")
            endif()
            add_test(NAME ${_prefix}_${_layout}_${_variant}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda" --camera /World/Camera
                    --width 160 --height 120 --spp 8 --device vulkan ${_prism_fixed_sampling} --seed 0 ${_extra}
                    --output "${_prism_kf}/dispatch_${_layout}_${_variant}.exr")
            set_tests_properties(${_prefix}_${_layout}_${_variant} PROPERTIES ENVIRONMENT "${_env}"
                FIXTURES_SETUP ${_prefix}_${_layout}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU;on host copies")
        endforeach()
        add_test(NAME ${_prefix}_${_layout}_match
            COMMAND prism_compare_images "${_prism_kf}/dispatch_${_layout}_one_row.exr"
                "${_prism_kf}/dispatch_${_layout}_rows.exr" --exact)
        set_tests_properties(${_prefix}_${_layout}_match PROPERTIES FIXTURES_REQUIRED ${_prefix}_${_layout})
    endforeach()
    if(PRISM_ENABLE_VK_OIDN)
        add_test(NAME ${_prefix}_denoise_match_denoised
            COMMAND prism_compare_images "${_prism_kf}/dispatch_denoise_one_row.exr"
                "${_prism_kf}/dispatch_denoise_rows.exr" --exact --layer denoised)
        set_tests_properties(${_prefix}_denoise_match_denoised PROPERTIES FIXTURES_REQUIRED ${_prefix}_denoise)
    endif()
    # Images are traced in parts of the pixel list: a tiny target time cuts
    # them into the smallest parts, a huge one into none. The images are
    # bit-identical, with adaptive lists, scattering media, texture streaming,
    # the denoiser's guides, the caustic pass's light paths, motion blur and volumes.
    set(_prism_part_cases surfaces media streaming guides caustic motion)
    if(PRISM_ENABLE_OPENVDB)
        list(APPEND _prism_part_cases volumes)
    endif()
    foreach(_case IN LISTS _prism_part_cases)
        set(_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/sss_glossy_cube.usda")
        set(_extra --denoise none)
        if(_case STREQUAL "surfaces")
            set(_scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda")
        elseif(_case STREQUAL "streaming")
            set(_scene "${CMAKE_BINARY_DIR}/hydra/streaming/streaming_media.usda")
        elseif(_case STREQUAL "guides")
            set(_extra --denoise aov)
        elseif(_case STREQUAL "caustic")
            set(_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/caustic_tumbler.usda")
            list(APPEND _extra --caustic-pass on)
        elseif(_case STREQUAL "motion")
            set(_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/motion_transform.usda")
            list(APPEND _extra --time 1)
        elseif(_case STREQUAL "volumes")
            set(_scene "${CMAKE_BINARY_DIR}/volume_fixture/volume_material.usda")
        endif()
        foreach(_variant parts whole)
            set(_env "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache")
            set(_fail "magenta error material;cannot render the scene on the GPU")
            if(_variant STREQUAL "parts")
                list(APPEND _env "PRISM_GPU_BATCH_TARGET_MS=0.001" "PRISM_GPU_VERBOSE=1")
                list(APPEND _fail " [0-9]?[0-9] dispatches")
            else()
                list(APPEND _env "PRISM_GPU_BATCH_TARGET_MS=10000")
            endif()
            add_test(NAME ${_prefix}_${_case}_${_variant}
                COMMAND PrismRT --scene "${_scene}" --camera /World/Camera --width 160 --height 160 --spp 48
                    --adaptive-threshold 0.05 --adaptive-min-samples 16 --seed 0 ${_extra} --device vulkan
                    --output "${_prism_kf}/dispatch_${_case}_${_variant}.exr")
            set_tests_properties(${_prefix}_${_case}_${_variant} PROPERTIES ENVIRONMENT "${_env}"
                FIXTURES_SETUP ${_prefix}_${_case} FAIL_REGULAR_EXPRESSION "${_fail}")
        endforeach()
        add_test(NAME ${_prefix}_${_case}_match
            COMMAND prism_compare_images "${_prism_kf}/dispatch_${_case}_whole.exr"
                "${_prism_kf}/dispatch_${_case}_parts.exr" --exact)
        set_tests_properties(${_prefix}_${_case}_match PROPERTIES FIXTURES_REQUIRED ${_prefix}_${_case})
    endforeach()
    set_tests_properties(${_prefix}_streaming_parts ${_prefix}_streaming_whole PROPERTIES
        FIXTURES_REQUIRED prism_streaming_fixture)
    if(PRISM_ENABLE_OPENVDB)
        set_tests_properties(${_prefix}_volumes_parts ${_prefix}_volumes_whole PROPERTIES
            FIXTURES_REQUIRED prism_volume_fixture)
    endif()
    if(PRISM_ENABLE_VK_OIDN)
        add_test(NAME ${_prefix}_guides_match_denoised
            COMMAND prism_compare_images "${_prism_kf}/dispatch_guides_whole.exr"
                "${_prism_kf}/dispatch_guides_parts.exr" --exact --layer denoised)
        set_tests_properties(${_prefix}_guides_match_denoised PROPERTIES FIXTURES_REQUIRED ${_prefix}_guides)
    endif()
endif()

# Work that is stopped between its parts leaves nothing behind: the image, the
# passes and the preview after it are bit-identical to undisturbed ones, also
# with streamed textures and with volumes.
if(PRISM_BUILD_HYDRA AND TARGET prism_compare_images AND (PRISM_ENABLE_VULKAN OR PRISM_ENABLE_METAL))
    add_executable(prism_gpu_stopped_parts_test tests/unit/devices/gpu_stopped_parts_test.cpp)
    target_link_libraries(prism_gpu_stopped_parts_test PRIVATE PrismRT::core prism_usd ${PXR_LIBRARIES})
    foreach(_device vulkan metal)
        string(TOUPPER ${_device} _option)
        if(PRISM_ENABLE_${_option})
            add_test(NAME prism_gpu_stopped_parts_${_device} COMMAND prism_gpu_stopped_parts_test ${_device}
                "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda")
            set(_stopped_parts_tests prism_gpu_stopped_parts_${_device})
            # The Metal device keeps every texture resident: it has no streaming to stop.
            if(_device STREQUAL "vulkan")
                add_test(NAME prism_gpu_stopped_parts_streaming_${_device} COMMAND prism_gpu_stopped_parts_test ${_device}
                    "${CMAKE_BINARY_DIR}/hydra/streaming/streaming_media.usda" streamed)
                set_tests_properties(prism_gpu_stopped_parts_streaming_${_device} PROPERTIES
                    FIXTURES_REQUIRED prism_streaming_fixture)
                list(APPEND _stopped_parts_tests prism_gpu_stopped_parts_streaming_${_device})
            endif()
            set_tests_properties(${_stopped_parts_tests} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache;PRISM_GPU_STREAMING_THRESHOLD=0"
                LABELS gpu RESOURCE_LOCK gpu TIMEOUT 900)
            if(PRISM_ENABLE_OPENVDB)
                add_test(NAME prism_gpu_stopped_parts_volumes_${_device} COMMAND prism_gpu_stopped_parts_test ${_device}
                    "${CMAKE_BINARY_DIR}/volume_fixture/volume_material.usda")
                set_tests_properties(prism_gpu_stopped_parts_volumes_${_device} PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache"
                    LABELS gpu RESOURCE_LOCK gpu TIMEOUT 900 FIXTURES_REQUIRED prism_volume_fixture)
            endif()
        endif()
    endforeach()
endif()

# Previews that stay on the card (device/card_picture.h) against the way through host memory, their
# memory, their copies into OpenGL textures, and a device that is lost while a viewport holds them.
set(_prism_card_preview_gl "")
if(WIN32)
    set(_prism_card_preview_gl opengl32 user32 gdi32)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(OpenGL QUIET COMPONENTS EGL)
    if(TARGET OpenGL::EGL)
        set(_prism_card_preview_gl OpenGL::EGL ${CMAKE_DL_LIBS})
    endif()
endif()
if(_prism_card_preview_gl AND PRISM_BUILD_HYDRA AND PRISM_ENABLE_VULKAN)
    add_executable(prism_card_preview_test tests/unit/devices/card_preview_test.cpp src/hydra/vulkan_to_gl.cpp)
    target_link_libraries(prism_card_preview_test PRIVATE
        PrismRT::core prism_usd hgi garch ${PXR_LIBRARIES} ${_prism_card_preview_gl})
    foreach(_case kept opengl lost)
        add_test(NAME prism_card_preview_${_case}_vulkan COMMAND prism_card_preview_test
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda" ${_case})
        set_tests_properties(prism_card_preview_${_case}_vulkan PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache"
            LABELS gpu RESOURCE_LOCK gpu SKIP_RETURN_CODE 77 TIMEOUT 600)
    endforeach()
    # The previews go on through host memory, on the CPU device.
    set_property(TEST prism_card_preview_lost_vulkan APPEND PROPERTY
        ENVIRONMENT PRISM_GPU_SIMULATE_DEVICE_LOST=5 PRISM_GPU_STRICT=0)
elseif(PRISM_ENABLE_METAL AND PRISM_BUILD_HYDRA)
    # The Metal device's; prism_hydra_stock_presentation_* has their copies into HgiMetal's textures.
    add_executable(prism_card_preview_test tests/unit/devices/card_preview_test.cpp)
    target_link_libraries(prism_card_preview_test PRIVATE PrismRT::core prism_usd ${PXR_LIBRARIES})
    foreach(_case kept lost)
        add_test(NAME prism_card_preview_${_case}_metal COMMAND prism_card_preview_test
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda" ${_case})
        set_tests_properties(prism_card_preview_${_case}_metal PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache"
            LABELS gpu RESOURCE_LOCK gpu SKIP_RETURN_CODE 77 TIMEOUT 600)
    endforeach()
    set_property(TEST prism_card_preview_lost_metal APPEND PROPERTY
        ENVIRONMENT PRISM_GPU_SIMULATE_DEVICE_LOST=5 PRISM_GPU_STRICT=0)
endif()

# MDL layout parity: one material set in the compute kernel and as callable
# shaders (PRISM_VULKAN_CALLABLES=0 and 1), each against the CPU device.
# InOneWeekend has diffuse, metal and glass OpenPBR programs on small
# analytic spheres far from the camera, whose hit points once came out of
# the sphere test with errors above the spawned rays' offset: both layouts
# were darker than the CPU, by amounts that depended on the compiler's
# rounding of each layout's shader. Both layouts and the CPU draw the same
# random numbers, so every pair must agree well below the noise floor (the
# same render with another seed: 0.029 normalized RMSE, 8e-5 mean
# luminance); the old sphere test gave 0.6 of it and 9e-4 in the mean
# between the layouts, 4e-3 in the mean against the CPU.
if(PRISM_BUILD_HYDRA AND PRISM_ENABLE_VULKAN AND TARGET prism_compare_images)
    set(_prism_lp "${CMAKE_BINARY_DIR}/mdl_layout_parity")
    file(MAKE_DIRECTORY "${_prism_lp}")
    set(_prefix prism_mdl_layout_parity_vulkan)
    foreach(_variant kernel_0 kernel_1 callables_0 cpu_0 cpu_1)
        string(REGEX MATCH "[0-9]$" _seed "${_variant}")
        set(_env "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache")
        set(_device vulkan)
        if(_variant MATCHES "^kernel")
            list(APPEND _env "PRISM_VULKAN_CALLABLES=0")
        elseif(_variant MATCHES "^callables")
            list(APPEND _env "PRISM_VULKAN_CALLABLES=1")
        else()
            set(_device cpu)
        endif()
        add_test(NAME ${_prefix}_${_variant}
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/InOneWeekend.usda"
                --camera /World/Camera --width 320 --height 180 --spp 64 --device ${_device}
                ${_prism_fixed_sampling} --seed ${_seed} --denoise none --output "${_prism_lp}/${_variant}.exr")
        set_tests_properties(${_prefix}_${_variant} PROPERTIES ENVIRONMENT "${_env}"
            FIXTURES_SETUP ${_prefix}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
    endforeach()
    add_test(NAME ${_prefix}_layouts
        COMMAND prism_compare_images "${_prism_lp}/kernel_0.exr" "${_prism_lp}/callables_0.exr"
            --floor "${_prism_lp}/kernel_1.exr" 0.25 --mean-tolerance 3e-4)
    foreach(_layout kernel callables)
        add_test(NAME ${_prefix}_${_layout}_cpu
            COMMAND prism_compare_images "${_prism_lp}/cpu_0.exr" "${_prism_lp}/${_layout}_0.exr"
                --floor "${_prism_lp}/cpu_1.exr" 0.25 --mean-tolerance 3e-4)
    endforeach()
    set_tests_properties(${_prefix}_layouts ${_prefix}_kernel_cpu ${_prefix}_callables_cpu PROPERTIES
        FIXTURES_REQUIRED ${_prefix})
endif()

# Coat parity: OpenPBR coats on each GPU device against the CPU. One sphere per
# fixture: a smooth coat over a smooth metal and a rough coat over a rough
# metal, where the coat-darkening repair changes the image (a render without
# it is 0.15 and 0.06 normalized RMSE from the CPU's, 11% and 5% in mean
# luminance), and a rough coat over a rough dielectric base. The devices draw
# the same random numbers, so one seed agrees to rounding (3e-5 or less); the
# tolerance is a quarter of the CPU's own noise floor, the same render with
# another seed (0.037, 0.009 and 0.008 normalized RMSE, 7e-4 or less in the mean).
if(PRISM_BUILD_HYDRA AND TARGET prism_compare_images)
    set(_prism_cpar "${CMAKE_BINARY_DIR}/coat_parity")
    file(MAKE_DIRECTORY "${_prism_cpar}")
    set(_prism_coat_gpu_devices "")
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_coat_gpu_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_coat_gpu_devices metal)
    endif()
    foreach(_device IN LISTS _prism_coat_gpu_devices)
        foreach(_variant smooth rough metal)
            set(_prefix prism_coat_parity_${_variant}_${_device})
            foreach(_render cpu_1 cpu_2 ${_device})
                string(REGEX MATCH "[0-9]$" _seed "${_render}")
                if(NOT _seed)
                    set(_seed 1)
                endif()
                set(_render_device ${_device})
                if(_render MATCHES "^cpu")
                    set(_render_device cpu)
                endif()
                add_test(NAME ${_prefix}_render_${_render}
                    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/coat_parity_${_variant}.usda"
                        --camera /World/Camera --width 96 --height 96 --spp 256 --seed ${_seed}
                        ${_prism_fixed_sampling} --max-sample-radiance 0 --max-indirect-radiance 0
                        --device ${_render_device} --output "${_prism_cpar}/${_variant}_${_render}.exr")
                set_tests_properties(${_prefix}_render_${_render} PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache;PRISM_DEVICE=${_render_device}"
                    FIXTURES_SETUP ${_prefix}
                    FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
            endforeach()
            add_test(NAME ${_prefix}
                COMMAND prism_compare_images "${_prism_cpar}/${_variant}_cpu_1.exr" "${_prism_cpar}/${_variant}_${_device}.exr"
                    --floor "${_prism_cpar}/${_variant}_cpu_2.exr" 0.25 --mean-tolerance 3e-4)
            set_tests_properties(${_prefix} PROPERTIES FIXTURES_REQUIRED ${_prefix})
        endforeach()
        # The three coats in one stage, where the materials share a compiled
        # program (coat_parity_combined.usda): the whole image and each
        # sphere's window (--data-window renders only its pixels, equal to the
        # same pixels of the full render), so a sphere the others' error
        # would hide is checked on its own. On the CPU the shared program
        # agrees with the materials compiled on their own to rounding, and
        # without the coat-darkening repair the left and right spheres'
        # windows are 0.09 and 0.04 normalized RMSE from the render with it
        # (the windows' noise floors: 0.019, 0.013). Seeds as above, with every
        # sample's radiance clamped to 4, the same on both devices: the smooth
        # gold sphere's highlight has a few pixels of 30 to 70 that a handful
        # of samples decide, and a device that rounds a path differently moves
        # them (left window, unclamped, another device's divergence:
        # 0.0127 against a tolerance of 0.0122); clamped, a divergence of
        # that kind stays below a quarter of the tolerance.
        foreach(_region whole left mid right)
            set(_window "")
            if(_region STREQUAL "left")
                set(_window --data-window 0,0,0.37,1)
            elseif(_region STREQUAL "mid")
                set(_window --data-window 0.37,0,0.63,1)
            elseif(_region STREQUAL "right")
                set(_window --data-window 0.63,0,1,1)
            endif()
            set(_prefix prism_coat_parity_combined_${_region}_${_device})
            foreach(_render cpu_1 cpu_2 ${_device})
                string(REGEX MATCH "[0-9]$" _seed "${_render}")
                if(NOT _seed)
                    set(_seed 1)
                endif()
                set(_render_device ${_device})
                if(_render MATCHES "^cpu")
                    set(_render_device cpu)
                endif()
                add_test(NAME ${_prefix}_render_${_render}
                    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/coat_parity_combined.usda"
                        --camera /World/Camera --width 192 --height 64 --spp 256 --seed ${_seed} ${_window}
                        ${_prism_fixed_sampling} --max-sample-radiance 4 --max-indirect-radiance 0
                        --device ${_render_device} --output "${_prism_cpar}/combined_${_region}_${_render}.exr")
                set_tests_properties(${_prefix}_render_${_render} PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache;PRISM_DEVICE=${_render_device}"
                    FIXTURES_SETUP ${_prefix}
                    FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
            endforeach()
            add_test(NAME ${_prefix}
                COMMAND prism_compare_images "${_prism_cpar}/combined_${_region}_cpu_1.exr"
                    "${_prism_cpar}/combined_${_region}_${_device}.exr"
                    --floor "${_prism_cpar}/combined_${_region}_cpu_2.exr" 0.25 --mean-tolerance 3e-4)
            set_tests_properties(${_prefix} PROPERTIES FIXTURES_REQUIRED ${_prefix})
        endforeach()
    endforeach()
endif()

# Rays leaving a large triangle on each GPU device against the CPU: a white
# diffuse plane 10000 units wide in a white furnace, seen near its middle
# (large_triangle_furnace.usda). Without an offset for the rounding error of
# the GPU's triangle test, which grows with the triangle's size, about a third
# of the light samples met the plane they left and the image was over ten
# times noisier than the CPU's. Seeds and tolerances as for the coat parity
# tests above.
if(PRISM_BUILD_HYDRA AND TARGET prism_compare_images)
    set(_prism_ltpar "${CMAKE_BINARY_DIR}/large_triangle_parity")
    file(MAKE_DIRECTORY "${_prism_ltpar}")
    foreach(_device IN LISTS _prism_coat_gpu_devices)
        set(_prefix prism_large_triangle_parity_${_device})
        foreach(_render cpu_1 cpu_2 ${_device})
            string(REGEX MATCH "[0-9]$" _seed "${_render}")
            if(NOT _seed)
                set(_seed 1)
            endif()
            set(_render_device ${_device})
            if(_render MATCHES "^cpu")
                set(_render_device cpu)
            endif()
            add_test(NAME ${_prefix}_render_${_render}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/large_triangle_furnace.usda"
                    --camera /World/Camera --width 64 --height 64 --spp 64 --seed ${_seed}
                    ${_prism_fixed_sampling} --max-sample-radiance 0 --max-indirect-radiance 0
                    --device ${_render_device} --output "${_prism_ltpar}/${_render}.exr")
            set_tests_properties(${_prefix}_render_${_render} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache;PRISM_DEVICE=${_render_device}"
                FIXTURES_SETUP ${_prefix}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        endforeach()
        add_test(NAME ${_prefix}
            COMMAND prism_compare_images "${_prism_ltpar}/cpu_1.exr" "${_prism_ltpar}/${_device}.exr"
                --floor "${_prism_ltpar}/cpu_2.exr" 0.25 --mean-tolerance 3e-4)
        set_tests_properties(${_prefix} PROPERTIES FIXTURES_REQUIRED ${_prefix})
    endforeach()
endif()

# Specular layering: OpenPBR's and standard_surface's dielectric specular layer
# over a coloured diffuse base on each GPU device against the CPU, one sphere
# per fixture and the two materials with a specular_weight 0 sphere in one
# stage (specular_layering_*.usda). The repair that layers the diffuse base by
# the specular lobe's albedo changes these images; the CPU checks that it does
# are in prism_specular_layering_*_repair_effect. Seeds and tolerances as for
# the coat parity tests above.
if(PRISM_BUILD_HYDRA AND TARGET prism_compare_images)
    set(_prism_slpar "${CMAKE_BINARY_DIR}/specular_layering_parity")
    file(MAKE_DIRECTORY "${_prism_slpar}")
    foreach(_device IN LISTS _prism_coat_gpu_devices)
        foreach(_variant openpbr standard combined)
            set(_size --width 96 --height 96)
            if(_variant STREQUAL "combined")
                set(_size --width 192 --height 64)
            endif()
            set(_prefix prism_specular_layering_${_variant}_${_device})
            foreach(_render cpu_1 cpu_2 ${_device})
                string(REGEX MATCH "[0-9]$" _seed "${_render}")
                if(NOT _seed)
                    set(_seed 1)
                endif()
                set(_render_device ${_device})
                if(_render MATCHES "^cpu")
                    set(_render_device cpu)
                endif()
                add_test(NAME ${_prefix}_render_${_render}
                    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/specular_layering_${_variant}.usda"
                        --camera /World/Camera ${_size} --spp 256 --seed ${_seed}
                        ${_prism_fixed_sampling} --max-sample-radiance 0 --max-indirect-radiance 0
                        --device ${_render_device} --output "${_prism_slpar}/${_variant}_${_render}.exr")
                set_tests_properties(${_prefix}_render_${_render} PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache;PRISM_DEVICE=${_render_device}"
                    FIXTURES_SETUP ${_prefix}
                    FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
            endforeach()
            add_test(NAME ${_prefix}
                COMMAND prism_compare_images "${_prism_slpar}/${_variant}_cpu_1.exr" "${_prism_slpar}/${_variant}_${_device}.exr"
                    --floor "${_prism_slpar}/${_variant}_cpu_2.exr" 0.25 --mean-tolerance 3e-4)
            set_tests_properties(${_prefix} PROPERTIES FIXTURES_REQUIRED ${_prefix})
        endforeach()
    endforeach()
endif()

# Anisotropic specular on each GPU device against the CPU: a white plane in a
# white furnace at a grazing angle (aniso_parity_*.usda), with OpenPBR's
# anisotropy 0.9 and the tangent along the diagonal, standard_surface's 0.9
# viewed along the bitangent, and OpenPBR's 0.5 viewed along the tangent.
# Seeds and tolerances as for the coat parity tests above (the CPU's noise
# floor, the same render with another seed: 0.013, 0.011 and 0.013 normalized
# RMSE, 2e-4 or less in the mean).
if(PRISM_BUILD_HYDRA AND TARGET prism_compare_images)
    set(_prism_apar "${CMAKE_BINARY_DIR}/aniso_parity")
    file(MAKE_DIRECTORY "${_prism_apar}")
    foreach(_device IN LISTS _prism_coat_gpu_devices)
        foreach(_variant openpbr_diagonal standard_bitangent openpbr_tangent)
            set(_prefix prism_aniso_parity_${_variant}_${_device})
            foreach(_render cpu_1 cpu_2 ${_device})
                string(REGEX MATCH "[0-9]$" _seed "${_render}")
                if(NOT _seed)
                    set(_seed 1)
                endif()
                set(_render_device ${_device})
                if(_render MATCHES "^cpu")
                    set(_render_device cpu)
                endif()
                add_test(NAME ${_prefix}_render_${_render}
                    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/aniso_parity_${_variant}.usda"
                        --camera /World/Camera --width 64 --height 64 --spp 256 --seed ${_seed}
                        ${_prism_fixed_sampling} --max-sample-radiance 0 --max-indirect-radiance 0
                        --device ${_render_device} --output "${_prism_apar}/${_variant}_${_render}.exr")
                set_tests_properties(${_prefix}_render_${_render} PROPERTIES
                    ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache;PRISM_DEVICE=${_render_device}"
                    FIXTURES_SETUP ${_prefix}
                    FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
            endforeach()
            add_test(NAME ${_prefix}
                COMMAND prism_compare_images "${_prism_apar}/${_variant}_cpu_1.exr" "${_prism_apar}/${_variant}_${_device}.exr"
                    --floor "${_prism_apar}/${_variant}_cpu_2.exr" 0.25 --mean-tolerance 3e-4)
            set_tests_properties(${_prefix} PROPERTIES FIXTURES_REQUIRED ${_prefix})
        endforeach()
    endforeach()
endif()

# The caustic pass on the GPU devices (--caustic-pass on): the light paths of
# each fixture (an area light over a mirror, a glass tumbler, a point light
# over a mirror, a sphere light in a glass globe whose paths MNEE owns,
# the tumbler of dispersive glass, whose light paths draw a wavelength,
# dispersive glass beside glass whose paths MNEE owns, and a prism that
# reflects an emissive triangle's light totally;
# light paths aimed through a slit, from mirrored emissive triangles, at a
# bead in front of a mirror and at many placed surfaces;
# the mirror with the default pixel filter too; adaptive sampling, whose rounds
# trace fewer light paths than they list pixels; and light paths traced in
# parts) against the CPU's at the noise
# floor (the devices share the seeds of the light paths, so they agree far
# below it), through the CLI's rounds per
# sample and through Hydra's pass. And on the GPU alone, the pass's image
# against the path tracer's at many samples: the same mean (consistency).
# Both devices run both layouts: the kernel with the material code, and the
# kernel or raygen shader with material callables (metal_callables,
# vulkan_callables).
set(_prism_caustic_gpu_variants "")
if(PRISM_ENABLE_METAL)
    list(APPEND _prism_caustic_gpu_variants metal metal_callables)
endif()
if(PRISM_ENABLE_VULKAN)
    list(APPEND _prism_caustic_gpu_variants vulkan vulkan_callables)
endif()
if(PRISM_BUILD_HYDRA AND TARGET prism_compare_images)
    foreach(_variant IN LISTS _prism_caustic_gpu_variants)
        set(_gpu ${_variant})
        set(_gpu_env "")
        if(_variant STREQUAL "vulkan")
            set(_gpu_env "PRISM_VULKAN_CALLABLES=0")
        elseif(_variant STREQUAL "vulkan_callables")
            set(_gpu vulkan)
            set(_gpu_env "PRISM_VULKAN_CALLABLES=1")
        elseif(_variant STREQUAL "metal")
            set(_gpu_env "PRISM_METAL_CALLABLES=0")
        elseif(_variant STREQUAL "metal_callables")
            set(_gpu metal)
            set(_gpu_env "PRISM_METAL_CALLABLES=1")
        endif()
        set(_prism_cpm "${CMAKE_BINARY_DIR}/caustic_parity_${_variant}")
        file(MAKE_DIRECTORY "${_prism_cpm}")
        set(_prism_cpm_env "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_cpm}/cache")
        foreach(_case "mirror;caustic_mirror;" "tumbler;caustic_tumbler;" "point;caustic_point;"
                      "filtered;caustic_mirror;--pixel-filter;blackmanHarris"
                      "mnee;mnee_caustic;--mnee;on;--default-dome;false"
                      "dispersive;caustic_dispersive_tumbler;"
                      "mixed;caustic_mixed_glass;--mnee;on;--default-dome;false"
                      "prism;caustic_prism;--default-dome;false"
                      "slit;caustic_slit;--default-dome;false"
                      "mirrored;caustic_mirrored_emitter;--default-dome;false"
                      "rim;caustic_rim;--default-dome;false"
                      "bathroom;caustic_bathroom;--default-dome;false"
                      "sun;caustic_sun;--default-dome;false"
                      "lamps;caustic_sun_lamps;--default-dome;false"
                      "adaptive;caustic_mixed_glass;--default-dome;false;--adaptive-threshold;0.05;--adaptive-min-samples;16"
                      "parts;caustic_dispersive_tumbler;")
            list(GET _case 0 _name)
            list(GET _case 1 _scene)
            list(SUBLIST _case 2 -1 _extra)
            set(_prefix prism_caustic_parity_${_name}_${_variant})
            foreach(_render cpu_1 cpu_2 ${_gpu})
                string(REGEX MATCH "[0-9]$" _seed "${_render}")
                if(NOT _seed)
                    set(_seed 1)
                endif()
                set(_device ${_gpu})
                set(_env "${_prism_cpm_env}")
                list(APPEND _env ${_gpu_env})
                set(_fail "magenta error material;cannot render the scene on the GPU")
                if(_render MATCHES "^cpu")
                    set(_device cpu)
                    set(_env "${_prism_cpm_env}")
                elseif(_name STREQUAL "parts")
                    # Whole, a sample is one dispatch of camera paths and one of light paths.
                    list(APPEND _env "PRISM_GPU_BATCH_TARGET_MS=0.001" "PRISM_GPU_VERBOSE=1")
                    list(APPEND _fail " 1?[0-9]?[0-9] dispatches")
                endif()
                add_test(NAME ${_prefix}_render_${_render}
                    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_scene}.usda"
                        --camera /World/Camera --width 96 --height 96 --spp 64 --seed ${_seed}
                        ${_prism_fixed_sampling} --max-indirect-radiance 0 --denoise none --no-progress
                        --caustic-pass on ${_extra} --device ${_device} --output "${_prism_cpm}/${_name}_${_render}.exr")
                set_tests_properties(${_prefix}_render_${_render} PROPERTIES
                    ENVIRONMENT "${_env};PRISM_DEVICE=${_device}"
                    FIXTURES_SETUP ${_prefix}
                    FAIL_REGULAR_EXPRESSION "${_fail}")
                if(_name STREQUAL "adaptive")
                    # Some pixels stopped before the others.
                    set_tests_properties(${_prefix}_render_${_render} PROPERTIES
                        PASS_REGULAR_EXPRESSION "[(]adaptive, mean [0-9.]+, [0-9][0-9]?([.][0-9]+)?% of pixels at the maximum")
                endif()
            endforeach()
            add_test(NAME ${_prefix}
                COMMAND prism_compare_images "${_prism_cpm}/${_name}_cpu_1.exr" "${_prism_cpm}/${_name}_${_gpu}.exr"
                    --floor "${_prism_cpm}/${_name}_cpu_2.exr" 0.25 --mean-tolerance 0.01)
            set_tests_properties(${_prefix} PROPERTIES FIXTURES_REQUIRED ${_prefix})
        endforeach()
        set(_prefix prism_caustic_parity_hydra_${_variant})
        foreach(_render cpu ${_gpu} parts)
            set(_device ${_gpu})
            set(_env "${_prism_cpm_env}")
            list(APPEND _env ${_gpu_env})
            set(_fail "magenta error material;cannot render the scene on the GPU")
            if(_render STREQUAL "cpu")
                set(_device cpu)
                set(_env "${_prism_cpm_env}")
            elseif(_render STREQUAL "parts")
                list(APPEND _env "PRISM_GPU_BATCH_TARGET_MS=0.001" "PRISM_GPU_VERBOSE=1")
                list(APPEND _fail " 1 dispatches")
            endif()
            add_test(NAME ${_prefix}_render_${_render}
                COMMAND prism_hydra_render "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/caustic_tumbler.usda"
                    /World/Camera "${_prism_cpm}/hydra_tumbler_${_render}.exr" 96 96 64 ${_prism_fixed_sampling}
                    --seed 1 --caustic-pass on --indirect-clamp 0)
            set_tests_properties(${_prefix}_render_${_render} PROPERTIES
                ENVIRONMENT "${_env};PRISM_DEVICE=${_device}"
                FIXTURES_SETUP ${_prefix}
                FAIL_REGULAR_EXPRESSION "${_fail}")
        endforeach()
        add_test(NAME ${_prefix}
            COMMAND prism_compare_images "${_prism_cpm}/hydra_tumbler_cpu.exr" "${_prism_cpm}/hydra_tumbler_${_gpu}.exr"
                --floor "${_prism_cpm}/tumbler_cpu_2.exr" 0.25 --mean-tolerance 0.01)
        set_tests_properties(${_prefix} PROPERTIES
            FIXTURES_REQUIRED "${_prefix};prism_caustic_parity_tumbler_${_variant}")
        # A pass traced in parts is the pass traced whole.
        add_test(NAME ${_prefix}_parts
            COMMAND prism_compare_images "${_prism_cpm}/hydra_tumbler_${_gpu}.exr" "${_prism_cpm}/hydra_tumbler_parts.exr"
                --exact)
        set_tests_properties(${_prefix}_parts PROPERTIES FIXTURES_REQUIRED ${_prefix})
        set(_prefix prism_caustic_consistency_${_variant})
        set(_env "${_prism_cpm_env}")
        list(APPEND _env ${_gpu_env})
        foreach(_mode on off)
            add_test(NAME ${_prefix}_render_${_mode}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/caustic_mirror.usda"
                    --camera /World/Camera --width 96 --height 96 --spp 1024 --seed 1
                    ${_prism_fixed_sampling} --max-indirect-radiance 0 --denoise none --no-progress
                    --caustic-pass ${_mode} --device ${_gpu} --output "${_prism_cpm}/consistency_${_mode}.exr")
            set_tests_properties(${_prefix}_render_${_mode} PROPERTIES
                ENVIRONMENT "${_env};PRISM_DEVICE=${_gpu}"
                FIXTURES_SETUP ${_prefix}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
        endforeach()
        add_test(NAME ${_prefix}
            COMMAND prism_compare_images "${_prism_cpm}/consistency_off.exr" "${_prism_cpm}/consistency_on.exr"
                --tolerance 0.5 --mean-tolerance 0.01)
        set_tests_properties(${_prefix} PROPERTIES FIXTURES_REQUIRED ${_prefix})
        # Aimed light paths and camera paths that share a caustic (PrismRenderTests.cmake).
        prism_add_caustic_aim_consistency(prism_caustic_aim_consistency_${_variant} ${_gpu} "${_prism_cpm}" "${_env}")
    endforeach()
endif()

# The GPU cost profile (PRISM_GPU_COST_PROFILE): with the switch the image is
# the one without it (to rounding with callables), and the profile's stages
# add up to its total; in both Vulkan layouts (compute kernel; raygen shader
# with material callables). A device without the device-scope shader clock
# skips the profiled render.
if(PRISM_BUILD_HYDRA AND PRISM_ENABLE_VULKAN AND TARGET prism_compare_images)
    set(_prism_cp "${CMAKE_BINARY_DIR}/cost_profile")
    file(MAKE_DIRECTORY "${_prism_cp}")
    add_executable(prism_gpu_cost_profile_check tests/unit/devices/gpu_cost_profile_check.cpp)
    target_link_libraries(prism_gpu_cost_profile_check PRIVATE OpenImageIO::OpenImageIO)
    foreach(_layout kernel callables)
        set(_prefix prism_cost_profile_${_layout}_vulkan)
        set(_env "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache")
        if(_layout STREQUAL "callables")
            list(APPEND _env "PRISM_VULKAN_CALLABLES=1")
        else()
            list(APPEND _env "PRISM_VULKAN_CALLABLES=0")
        endif()
        foreach(_variant off on)
            set(_variant_env ${_env})
            if(_variant STREQUAL "on")
                list(APPEND _variant_env "PRISM_GPU_COST_PROFILE=${_prism_cp}/${_layout}_profile.exr")
            endif()
            add_test(NAME ${_prefix}_${_variant}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/cutout_medium.usda"
                    --camera /World/Camera --width 64 --height 48 --spp 8 --device vulkan ${_prism_fixed_sampling}
                    --seed 0 --output "${_prism_cp}/${_layout}_${_variant}.exr")
            set_tests_properties(${_prefix}_${_variant} PROPERTIES ENVIRONMENT "${_variant_env}"
                FIXTURES_SETUP ${_prefix}
                FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU;cost profile not")
        endforeach()
        set_tests_properties(${_prefix}_on PROPERTIES
            SKIP_REGULAR_EXPRESSION "has no device shader clock"
            PASS_REGULAR_EXPRESSION "cost profile 64x48, 24576 samples")
        # The compute kernel is bit-identical; a raygen variant can round differently in the
        # driver's code (as the kernel features' raygen variants do), so paths may diverge.
        if(_layout STREQUAL "kernel")
            set(_compare --exact)
        else()
            set(_compare --tolerance 5e-7 --mean-tolerance 5e-7)
        endif()
        add_test(NAME ${_prefix}_match
            COMMAND prism_compare_images "${_prism_cp}/${_layout}_off.exr" "${_prism_cp}/${_layout}_on.exr" ${_compare})
        add_test(NAME ${_prefix}_check
            COMMAND prism_gpu_cost_profile_check "${_prism_cp}/${_layout}_profile.exr" 8)
        set_tests_properties(${_prefix}_match ${_prefix}_check PROPERTIES FIXTURES_REQUIRED ${_prefix})
        set_tests_properties(${_prefix}_check PROPERTIES SKIP_RETURN_CODE 77)
    endforeach()
endif()

# Driver statistics of the compute kernel (PRISM_VULKAN_PIPELINE_STATS): the
# render logs at least one statistic of an executable. A device without
# VK_KHR_pipeline_executable_properties, or a driver that reports no
# executables, skips.
if(PRISM_BUILD_HYDRA AND PRISM_ENABLE_VULKAN)
    add_test(NAME prism_pipeline_stats_vulkan
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/cutout_medium.usda"
            --camera /World/Camera --width 32 --height 24 --spp 1 --device vulkan ${_prism_fixed_sampling}
            --seed 0 --output "${CMAKE_BINARY_DIR}/pipeline_stats_vulkan.exr")
    set_tests_properties(prism_pipeline_stats_vulkan PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache;PRISM_VULKAN_CALLABLES=0;PRISM_VULKAN_PIPELINE_STATS=1"
        PASS_REGULAR_EXPRESSION "compute kernel executable [0-9]+ '[^']*' \\(subgroup [0-9]+\\): [^=]+=[0-9]"
        SKIP_REGULAR_EXPRESSION "has no pipeline executable statistics;the driver reports no executables"
        FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
endif()

# Metal kernel features: dispersion compiled in for a scene without
# dispersive materials (the wedge of dispersion 0) against the scene's own
# kernel, which leaves it out. The compute kernel is bit-identical.
if(PRISM_BUILD_HYDRA AND PRISM_ENABLE_METAL AND TARGET prism_compare_images)
    set(_prism_kf_metal "${CMAKE_BINARY_DIR}/kernel_features_metal")
    file(MAKE_DIRECTORY "${_prism_kf_metal}")
    set(_prefix prism_kernel_features_dispersion_metal)
    foreach(_variant all scene)
        set(_env "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache")
        if(_variant STREQUAL "all")
            list(APPEND _env "PRISM_GPU_KERNEL_FEATURES=dispersion")
        endif()
        add_test(NAME ${_prefix}_${_variant}
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/gltf/dispersion_prism_zero.gltf"
                --camera-position 0,0,12 --camera-target 0,0,0 --vfov 20 --env-color 0,0,0
                --width 96 --height 48 --spp 16 --device metal ${_prism_fixed_sampling} --seed 0
                --output "${_prism_kf_metal}/dispersion_${_variant}.exr")
        set_tests_properties(${_prefix}_${_variant} PROPERTIES ENVIRONMENT "${_env}"
            FIXTURES_SETUP ${_prefix}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
    endforeach()
    add_test(NAME ${_prefix}_match
        COMMAND prism_compare_images "${_prism_kf_metal}/dispersion_all.exr" "${_prism_kf_metal}/dispersion_scene.exr" --exact)
    set_tests_properties(${_prefix}_match PROPERTIES FIXTURES_REQUIRED ${_prefix})
endif()

# Metal's material layouts (PRISM_METAL_CALLABLES, layout_rules.h
# CallablesByPrograms): InOneWeekend's three programs in the compute kernel
# and as callables linked into the raygen kernel, each against the CPU
# device, with the noise floor of the Vulkan layout parity above; the light
# AOVs of the callable layout (its raygen kernel's variant, the callables
# shared) against the compute kernel's, layer by layer, and their sums; the
# variant built alongside in a Hydra render; and the layout across
# structural edits, with each program's callable compiled once
# (tests/unit/devices/metal_callables_edit_test.cpp).
if(PRISM_BUILD_HYDRA AND PRISM_ENABLE_METAL AND TARGET prism_compare_images)
    set(_prism_lp "${CMAKE_BINARY_DIR}/mdl_layout_parity_metal")
    file(MAKE_DIRECTORY "${_prism_lp}")
    set(_prefix prism_mdl_layout_parity_metal)
    foreach(_variant kernel_0 kernel_1 callables_0 cpu_0 cpu_1)
        string(REGEX MATCH "[0-9]$" _seed "${_variant}")
        set(_env "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache")
        set(_device metal)
        if(_variant MATCHES "^kernel")
            list(APPEND _env "PRISM_METAL_CALLABLES=0")
        elseif(_variant MATCHES "^callables")
            list(APPEND _env "PRISM_METAL_CALLABLES=1")
        else()
            set(_device cpu)
        endif()
        add_test(NAME ${_prefix}_${_variant}
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/InOneWeekend.usda"
                --camera /World/Camera --width 320 --height 180 --spp 64 --device ${_device}
                ${_prism_fixed_sampling} --seed ${_seed} --denoise none --output "${_prism_lp}/${_variant}.exr")
        set_tests_properties(${_prefix}_${_variant} PROPERTIES ENVIRONMENT "${_env}"
            FIXTURES_SETUP ${_prefix}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
    endforeach()
    add_test(NAME ${_prefix}_layouts
        COMMAND prism_compare_images "${_prism_lp}/kernel_0.exr" "${_prism_lp}/callables_0.exr"
            --floor "${_prism_lp}/kernel_1.exr" 0.25 --mean-tolerance 3e-4)
    foreach(_layout kernel callables)
        add_test(NAME ${_prefix}_${_layout}_cpu
            COMMAND prism_compare_images "${_prism_lp}/cpu_0.exr" "${_prism_lp}/${_layout}_0.exr"
                --floor "${_prism_lp}/cpu_1.exr" 0.25 --mean-tolerance 3e-4)
    endforeach()
    set_tests_properties(${_prefix}_layouts ${_prefix}_kernel_cpu ${_prefix}_callables_cpu PROPERTIES
        FIXTURES_REQUIRED ${_prefix})

    # Light AOVs: the same random numbers in both layouts, so the layers
    # agree to rounding (measured: 1e-6 normalized RMSE).
    set(_dir "${CMAKE_BINARY_DIR}/metal_callables_light_aovs")
    set(_prefix prism_metal_callables_light_aovs)
    foreach(_layout kernel callables)
        file(MAKE_DIRECTORY "${_dir}/${_layout}")
        set(_env "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache")
        if(_layout STREQUAL "kernel")
            list(APPEND _env "PRISM_METAL_CALLABLES=0")
        else()
            list(APPEND _env "PRISM_METAL_CALLABLES=1")
        endif()
        add_test(NAME ${_prefix}_${_layout}
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/light_aovs.usda"
                --device metal --output-dir "${_dir}/${_layout}" ${_prism_fixed_sampling} --seed 0)
        set_tests_properties(${_prefix}_${_layout} PROPERTIES ENVIRONMENT "${_env}"
            FIXTURES_SETUP ${_prefix}
            FAIL_REGULAR_EXPRESSION "magenta error material;cannot render the scene on the GPU")
    endforeach()
    set(_checks)
    foreach(_layer Albedo Diffuse Specular Emission Position)
        add_test(NAME ${_prefix}_${_layer}_match
            COMMAND prism_compare_images "${_dir}/kernel/light_aovs.exr" "${_dir}/callables/light_aovs.exr"
                --layer ${_layer} --tolerance 1e-4 --mean-tolerance 1e-5)
        list(APPEND _checks ${_prefix}_${_layer}_match)
    endforeach()
    if(TARGET prism_scene_features_test)
        add_test(NAME ${_prefix}_features
            COMMAND prism_scene_features_test light_aovs "${_dir}/callables/light_aovs.exr")
        list(APPEND _checks ${_prefix}_features)
    endif()
    set_tests_properties(${_checks} PROPERTIES FIXTURES_REQUIRED ${_prefix})

    add_executable(prism_metal_callables_edit_test tests/unit/devices/metal_callables_edit_test.cpp)
    target_link_libraries(prism_metal_callables_edit_test PRIVATE prism)
    set(_dir "${CMAKE_BINARY_DIR}/metal_callables_edit")
    add_test(NAME prism_metal_callables_edit_clear COMMAND ${CMAKE_COMMAND} -E rm -rf "${_dir}/cache")
    set_tests_properties(prism_metal_callables_edit_clear PROPERTIES FIXTURES_SETUP prism_metal_callables_edit_clear)
    add_test(NAME prism_metal_callables_edit COMMAND prism_metal_callables_edit_test)
    set_tests_properties(prism_metal_callables_edit PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_dir}/cache;PRISM_LOAD_PROFILE=1;PRISM_METAL_CALLABLES=auto"
        FIXTURES_REQUIRED prism_metal_callables_edit_clear SKIP_RETURN_CODE 77 TIMEOUT 900)
endif()

# The compute kernel compiled in the background of a progressive render: from an empty cache, then
# with the raygen shaders in it.
if(PRISM_ENABLE_VULKAN)
    add_executable(prism_background_kernel_test tests/unit/devices/background_kernel_test.cpp)
    target_link_libraries(prism_background_kernel_test PRIVATE prism)
    set(_dir "${CMAKE_BINARY_DIR}/background_kernel")
    add_test(NAME prism_background_kernel_vulkan_clear COMMAND ${CMAKE_COMMAND} -E rm -rf "${_dir}/cache")
    add_test(NAME prism_background_kernel_vulkan_cold COMMAND prism_background_kernel_test cold)
    add_test(NAME prism_background_kernel_vulkan_raygen COMMAND prism_background_kernel_test raygen)
    add_test(NAME prism_background_kernel_vulkan COMMAND prism_background_kernel_test)
    set_tests_properties(prism_background_kernel_vulkan_clear PROPERTIES FIXTURES_SETUP prism_background_kernel_cold)
    set_tests_properties(prism_background_kernel_vulkan_cold prism_background_kernel_vulkan_raygen PROPERTIES
        FIXTURES_SETUP prism_background_kernel_vulkan)
    set_tests_properties(prism_background_kernel_vulkan_raygen PROPERTIES DEPENDS prism_background_kernel_vulkan_cold)
    set_tests_properties(prism_background_kernel_vulkan_cold prism_background_kernel_vulkan_raygen PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_dir}/cache;PRISM_GPU_VERBOSE=1"
        FIXTURES_REQUIRED prism_background_kernel_cold SKIP_RETURN_CODE 77 TIMEOUT 900)
    set_tests_properties(prism_background_kernel_vulkan PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_dir}/cache;PRISM_GPU_VERBOSE=1"
        FIXTURES_REQUIRED prism_background_kernel_vulkan SKIP_RETURN_CODE 77 TIMEOUT 1800)
endif()

# Link-unit translations on each GPU device: a render of the prune gallery with an empty cache,
# then one that reuses the stored translation, give the same image, and neither leaves a
# database element referenced when the translation's transaction commits.
foreach(_device vulkan metal)
    string(TOUPPER "${_device}" _upper)
    if(PRISM_BUILD_HYDRA AND PRISM_ENABLE_${_upper} AND TARGET prism_compare_images)
        set(_dir "${CMAKE_BINARY_DIR}/link_unit_reuse_${_device}")
        set(_prefix prism_link_unit_reuse_${_device})
        add_test(NAME ${_prefix}_clear COMMAND ${CMAKE_COMMAND} -E rm -rf "${_dir}/cache")
        set_tests_properties(${_prefix}_clear PROPERTIES FIXTURES_SETUP ${_prefix}_clear)
        foreach(_run cold warm)
            add_test(NAME ${_prefix}_${_run}
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/gpu/fixtures/prune_gallery.usda"
                    --camera /World/Camera --width 96 --height 96 --spp 4 --device ${_device}
                    ${_prism_fixed_sampling} --seed 0 --denoise none --no-progress --output "${_dir}/${_run}.exr")
            set_tests_properties(${_prefix}_${_run} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_dir}/cache"
                LABELS gpu RESOURCE_LOCK gpu
                FAIL_REGULAR_EXPRESSION "still referenced while transaction;magenta error material;cannot render the scene on the GPU")
        endforeach()
        set_tests_properties(${_prefix}_cold PROPERTIES
            FIXTURES_REQUIRED ${_prefix}_clear FIXTURES_SETUP ${_prefix}_cold)
        set_tests_properties(${_prefix}_warm PROPERTIES
            FIXTURES_REQUIRED "${_prefix}_clear;${_prefix}_cold" FIXTURES_SETUP ${_prefix}_warm)
        add_test(NAME ${_prefix}_match
            COMMAND prism_compare_images "${_dir}/cold.exr" "${_dir}/warm.exr" --exact)
        set_tests_properties(${_prefix}_match PROPERTIES FIXTURES_REQUIRED "${_prefix}_cold;${_prefix}_warm")
    endif()
endforeach()

# A texture of more UDIM tiles than a fixed table of 4096 image bindings holds
# (the tiles are generated into the build tree) renders on Vulkan, within the
# noise floor of a CPU render.
if(PRISM_ENABLE_VULKAN AND TARGET prism_compare_images AND Python3_EXECUTABLE)
    set(_dir "${CMAKE_BINARY_DIR}/udim_many_tiles")
    add_test(NAME prism_udim_many_tiles_generate
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/gpu/fixtures/udim_many/generate.py" "${_dir}")
    set_tests_properties(prism_udim_many_tiles_generate PROPERTIES FIXTURES_SETUP prism_udim_many_tiles_scene)
    foreach(_device cpu vulkan)
        add_test(NAME prism_udim_many_tiles_${_device}_render
            COMMAND PrismRT --scene "${_dir}/udim_many.usda" --camera /World/Camera --width 128 --height 128
                --spp 16 --device ${_device} ${_prism_fixed_sampling} --seed 0 --denoise none --no-progress
                --output "${_dir}/${_device}.exr")
        set_tests_properties(prism_udim_many_tiles_${_device}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_dir}/cache_${_device}"
            FIXTURES_REQUIRED prism_udim_many_tiles_scene FIXTURES_SETUP prism_udim_many_tiles_${_device}
            FAIL_REGULAR_EXPRESSION "too many images;magenta error material;cannot render the scene on the GPU"
            TIMEOUT 1800)
    endforeach()
    set_tests_properties(prism_udim_many_tiles_vulkan_render PROPERTIES LABELS gpu RESOURCE_LOCK gpu)
    add_test(NAME prism_udim_many_tiles_vulkan_parity
        COMMAND prism_compare_images "${_dir}/cpu.exr" "${_dir}/vulkan.exr")
    set_tests_properties(prism_udim_many_tiles_vulkan_parity PROPERTIES
        FIXTURES_REQUIRED "prism_udim_many_tiles_cpu;prism_udim_many_tiles_vulkan")
endif()
