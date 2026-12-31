# Hydra tools and tests: prism_compare_images, prism_hydra_render and the
# delegate's tests. Included from the top-level CMakeLists.txt with
# PRISM_BUILD_HYDRA, after the test environment is set.

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/compare_images.cpp")
    add_executable(prism_compare_images tests/hydra/compare_images.cpp)
    prism_enable_long_paths(prism_compare_images)
    target_link_libraries(prism_compare_images PRIVATE OpenImageIO::OpenImageIO)
    set_target_properties(prism_compare_images PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    add_test(NAME prism_compare_images_test
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/compare_images_test.py"
            $<TARGET_FILE:prism_compare_images>)
    set_tests_properties(prism_compare_images_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/render.cpp")
    add_executable(prism_hydra_render tests/hydra/render.cpp)
    prism_enable_long_paths(prism_hydra_render)
    target_include_directories(prism_hydra_render PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_render PRIVATE
        PrismRT::core usdImagingGL hd ${PXR_LIBRARIES} OpenImageIO::OpenImageIO)
    set_target_properties(prism_hydra_render PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    # Native instances of distinct prototypes cover the same pixels in fresh
    # processes, on the CPU (the stage numbers the prototypes in a different
    # order on each load, and with it the render index's prim ids).
    if(TARGET prism_compare_images)
        add_test(NAME prism_hydra_prim_id_fresh_process_test
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/prim_id_fresh_process.py"
                $<TARGET_FILE:prism_hydra_render> $<TARGET_FILE:prism_compare_images>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/native_prototype_order_inner.usda" prim_ids.exr)
        set_tests_properties(prism_hydra_prim_id_fresh_process_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu;PRISM_DISABLE_VULKAN=1")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/parity.usda")
        add_test(NAME prism_hydra_render_exercise
            COMMAND prism_hydra_render
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/parity.usda"
                "/World/Camera"
                "${CMAKE_BINARY_DIR}/hydra/parity_hydra.exr"
                128 128 16 --exercise ${_prism_fixed_sampling})
        set_tests_properties(prism_hydra_render_exercise PROPERTIES ENVIRONMENT "${_prism_test_environment}")
        add_test(NAME prism_hydra_transparent_background_export
            COMMAND prism_hydra_render
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/parity.usda"
                "/World/Camera"
                "${CMAKE_BINARY_DIR}/hydra/parity_hydra_transparent.exr"
                128 128 16 --hide-dome-background ${_prism_fixed_sampling})
        set_tests_properties(prism_hydra_transparent_background_export PROPERTIES
            ENVIRONMENT "${_prism_test_environment}")
        # A changed integrator setting must reach the render device: a
        # render switched to depth 1 matches one made at depth 1.
        add_test(NAME prism_hydra_depth1_render
            COMMAND prism_hydra_render
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/parity.usda"
                "/World/Camera" "${CMAKE_BINARY_DIR}/hydra/parity_depth1.exr"
                64 64 8 --max-depth 1 ${_prism_fixed_sampling})
        add_test(NAME prism_hydra_depth_change_render
            COMMAND prism_hydra_render
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/parity.usda"
                "/World/Camera" "${CMAKE_BINARY_DIR}/hydra/parity_depth_changed.exr"
                64 64 8 --change-depth 1 ${_prism_fixed_sampling})
        add_test(NAME prism_hydra_setting_change_test
            COMMAND prism_compare_images
                "${CMAKE_BINARY_DIR}/hydra/parity_depth1.exr"
                "${CMAKE_BINARY_DIR}/hydra/parity_depth_changed.exr" --exact)
        set_tests_properties(prism_hydra_depth1_render prism_hydra_depth_change_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_depth_change)
        set_tests_properties(prism_hydra_setting_change_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_REQUIRED prism_depth_change)
        if(PRISM_ENABLE_VULKAN AND TARGET prism_compare_images)
            # A scene the Vulkan device rejects up front (more images than it can bind;
            # PRISM_VULKAN_MAX_IMAGES=0 forces it) renders on the CPU device, after the
            # GPU scene is released, and matches a CPU render. The fallback is what it
            # checks: strict mode is off.
            add_test(NAME prism_hydra_vulkan_fallback_render
                COMMAND ${CMAKE_COMMAND}
                    "-DRENDER=$<TARGET_FILE:prism_hydra_render>"
                    "-DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/parity.usda"
                    "-DCAMERA=/World/Camera"
                    "-DOUTPUT=${CMAKE_BINARY_DIR}/hydra/parity_vulkan_fallback.exr"
                    "-DARGS=${_prism_fixed_sampling}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/vulkan_fallback_test.cmake")
            set_tests_properties(prism_hydra_vulkan_fallback_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=vulkan;PRISM_VULKAN_MAX_IMAGES=0;PRISM_GPU_VERBOSE=1;PRISM_GPU_STRICT=0"
                FIXTURES_SETUP prism_vulkan_fallback)
            add_test(NAME prism_hydra_vulkan_fallback_cpu_render
                COMMAND prism_hydra_render
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/parity.usda"
                    "/World/Camera" "${CMAKE_BINARY_DIR}/hydra/parity_vulkan_fallback_cpu.exr"
                    64 64 8 ${_prism_fixed_sampling})
            set_tests_properties(prism_hydra_vulkan_fallback_cpu_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
                FIXTURES_SETUP prism_vulkan_fallback)
            add_test(NAME prism_hydra_vulkan_fallback_test
                COMMAND prism_compare_images
                    "${CMAKE_BINARY_DIR}/hydra/parity_vulkan_fallback_cpu.exr"
                    "${CMAKE_BINARY_DIR}/hydra/parity_vulkan_fallback.exr" --exact)
            set_tests_properties(prism_hydra_vulkan_fallback_test PROPERTIES
                ENVIRONMENT "${_prism_test_environment}" FIXTURES_REQUIRED prism_vulkan_fallback)
        endif()
    endif()
    # A path leaving closed glass through a cutout hole leaves its medium:
    # a negligible medium then renders like none at all.
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/cutout_medium.usda")
        add_test(NAME prism_hydra_cutout_medium_render
            COMMAND prism_hydra_render
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/cutout_medium.usda"
                "/World/Camera" "${CMAKE_BINARY_DIR}/hydra/cutout_medium.exr" 64 64 16 ${_prism_fixed_sampling})
        add_test(NAME prism_hydra_cutout_clear_render
            COMMAND prism_hydra_render
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/cutout_clear.usda"
                "/World/Camera" "${CMAKE_BINARY_DIR}/hydra/cutout_clear.exr" 64 64 16 ${_prism_fixed_sampling})
        add_test(NAME prism_hydra_cutout_medium_test
            COMMAND prism_compare_images
                "${CMAKE_BINARY_DIR}/hydra/cutout_clear.exr" "${CMAKE_BINARY_DIR}/hydra/cutout_medium.exr")
        set_tests_properties(prism_hydra_cutout_medium_render prism_hydra_cutout_clear_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_cutout_medium)
        set_tests_properties(prism_hydra_cutout_medium_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_REQUIRED prism_cutout_medium)
    endif()
    # The filtered preview (a short path trace, filtered) under a constant
    # dome against the path-traced render of the same run: a rough metal
    # sphere, a diffuse one, and a coloured diffuse one on a black ground
    # (shadows from below); the RMSE allows the filter's residual noise. The
    # preview is traced at the view's size.
    # The rough metal's first filtered frame keeps a low-frequency residual
    # where the normal guide stops the filter across the sphere's quickly
    # turning normals, hence its looser RMSE; its mean must stay within 2%.
    # Without the host's default dome: the fixture's dome is the only light.
    foreach(_case "glossy|0.06|0.02" "diffuse|0.1|0.08" "occluded|0.15|0.08")
        string(REPLACE "|" ";" _case "${_case}")
        list(GET _case 0 _name)
        list(GET _case 1 _rmse)
        list(GET _case 2 _mean)
        set(_fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/filtered_${_name}_dome.usda")
        if(NOT EXISTS "${_fixture}")
            continue()
        endif()
        add_test(NAME prism_hydra_filtered_${_name}_dome_render
            COMMAND prism_hydra_render "${_fixture}"
                "/World/Camera" "${CMAKE_BINARY_DIR}/hydra/filtered_${_name}_dome.exr" 64 64 512
                --enable-interactive true --progressive-textures --preview-sequence 1 --preview-min-scale 1
                --preview-capture "${CMAKE_BINARY_DIR}/hydra/filtered_${_name}_dome_preview.exr"
                --default-dome false ${_prism_fixed_sampling})
        add_test(NAME prism_hydra_filtered_${_name}_dome_test
            COMMAND prism_compare_images
                "${CMAKE_BINARY_DIR}/hydra/filtered_${_name}_dome.exr"
                "${CMAKE_BINARY_DIR}/hydra/filtered_${_name}_dome_preview.exr"
                --tolerance ${_rmse} --mean-tolerance ${_mean} --crop 16 16 48 48)
        set_tests_properties(prism_hydra_filtered_${_name}_dome_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DEVICE=cpu"
            FIXTURES_SETUP prism_filtered_${_name}_dome)
        set_tests_properties(prism_hydra_filtered_${_name}_dome_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_REQUIRED prism_filtered_${_name}_dome)
    endforeach()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/animated.usda")
        add_test(NAME prism_hydra_animation_exercise
            COMMAND prism_hydra_render
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/animated.usda"
                "/World/Camera"
                "${CMAKE_BINARY_DIR}/hydra/animated_hydra.exr"
                64 64 16 --animation-exercise ${_prism_fixed_sampling})
        # Each frame against a fresh renderer, bit for bit. On Metal the
        # animated material's program set changes between frames, which moves
        # the session to callables (PRISM_METAL_CALLABLES auto) while a fresh
        # renderer of one frame keeps the kernel; the layouts agree to
        # rounding, so each layout is pinned for both.
        set_tests_properties(prism_hydra_animation_exercise PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_METAL_CALLABLES=0")
        if(PRISM_ENABLE_METAL)
            add_test(NAME prism_hydra_animation_exercise_metal_callables
                COMMAND prism_hydra_render
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/animated.usda"
                    "/World/Camera"
                    "${CMAKE_BINARY_DIR}/hydra/animated_hydra_callables.exr"
                    64 64 16 --animation-exercise ${_prism_fixed_sampling})
            set_tests_properties(prism_hydra_animation_exercise_metal_callables PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=metal;PRISM_METAL_CALLABLES=1")
        endif()
    endif()
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/edit_fuzz_test.cpp")
    # A seeded random edit sequence through the delegate and through the
    # public Scene: each updated image against a fresh build bit for bit,
    # the two front ends within the noise floor. CPU only.
    add_executable(prism_hydra_edit_fuzz tests/hydra/edit_fuzz_test.cpp)
    target_include_directories(prism_hydra_edit_fuzz PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_edit_fuzz PRIVATE PrismRT::core usdImagingGL hd ${PXR_LIBRARIES})
    set_target_properties(prism_hydra_edit_fuzz PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    add_test(NAME prism_hydra_edit_fuzz COMMAND prism_hydra_edit_fuzz 1 20)
    set_tests_properties(prism_hydra_edit_fuzz PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu;PRISM_DISABLE_VULKAN=1" TIMEOUT 900)
endif()
# The std::cerr capture of the Hydra tests stays intact under concurrent writers.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/cerr_capture_test.cpp")
    add_executable(prism_hydra_cerr_capture tests/hydra/cerr_capture_test.cpp)
    # std::thread needs libpthread before glibc 2.34.
    find_package(Threads REQUIRED)
    target_link_libraries(prism_hydra_cerr_capture PRIVATE Threads::Threads)
    set_target_properties(prism_hydra_cerr_capture PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    add_test(NAME prism_hydra_cerr_capture COMMAND prism_hydra_cerr_capture)
    set_tests_properties(prism_hydra_cerr_capture PROPERTIES TIMEOUT 300)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/kernel_features_edit_test.cpp" AND
   (PRISM_ENABLE_VULKAN OR PRISM_ENABLE_METAL))
    # Kernel features follow incremental edits on the GPU devices: an
    # edit that adds an analytic light or a sphere rebuilds the kernel
    # with it.
    add_executable(prism_hydra_kernel_features_vulkan tests/hydra/kernel_features_edit_test.cpp)
    target_include_directories(prism_hydra_kernel_features_vulkan PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_kernel_features_vulkan PRIVATE usdImagingGL hd ${PXR_LIBRARIES})
    set_target_properties(prism_hydra_kernel_features_vulkan PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    set(_prism_feature_devices "")
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_feature_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_feature_devices metal)
    endif()
    foreach(_device IN LISTS _prism_feature_devices)
        add_test(NAME prism_hydra_kernel_features_${_device}
            COMMAND prism_hydra_kernel_features_vulkan ${_device})
        set_tests_properties(prism_hydra_kernel_features_${_device} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_GPU_VERBOSE=1" TIMEOUT 900)
    endforeach()
    if(PRISM_ENABLE_METAL)
        set_tests_properties(prism_hydra_kernel_features_metal PROPERTIES LABELS gpu)
    endif()
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/edit_promotion_test.cpp")
    # A value edit of a material compiles it folded with the values edited so far kept as
    # arguments; later edits of those values bind.
    add_executable(prism_hydra_edit_promotion tests/hydra/edit_promotion_test.cpp)
    target_include_directories(prism_hydra_edit_promotion PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_edit_promotion PRIVATE usdImagingGL hd ${PXR_LIBRARIES})
    set_target_properties(prism_hydra_edit_promotion PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    set(_prism_promotion_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_promotion_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_promotion_devices metal)
    endif()
    # On Metal a promotion changes the material's program, which moves the
    # session to callables (PRISM_METAL_CALLABLES auto) while the fresh
    # session it is compared with bit for bit keeps the kernel: each layout
    # is pinned for both (metal: the kernel; metal_callables: callables).
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_promotion_devices metal_callables)
    endif()
    foreach(_device IN LISTS _prism_promotion_devices)
        set(_render_device ${_device})
        set(_layout "")
        if(_device STREQUAL "metal")
            set(_layout ";PRISM_METAL_CALLABLES=0")
        elseif(_device STREQUAL "metal_callables")
            set(_render_device metal)
            set(_layout ";PRISM_METAL_CALLABLES=1")
        endif()
        foreach(_scenario edits refold failure time)
            set(_test prism_hydra_edit_promotion_${_scenario}_${_device})
            add_test(NAME ${_test} COMMAND prism_hydra_edit_promotion ${_render_device} ${_scenario})
            set_tests_properties(${_test} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=${_render_device};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/edit_promotion/${_device}_${_scenario}${_layout}"
                TIMEOUT 1800)
            if(NOT _device STREQUAL "cpu")
                set_tests_properties(${_test} PROPERTIES LABELS gpu RESOURCE_LOCK gpu)
            endif()
        endforeach()
    endforeach()
endif()
# The edit-to-image latency of material value edits (a measurement tool, not a test).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fold_edit_latency.cpp")
    add_executable(prism_hydra_fold_edit_latency tests/hydra/fold_edit_latency.cpp)
    target_include_directories(prism_hydra_fold_edit_latency PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_fold_edit_latency PRIVATE usdImagingGL hd ${PXR_LIBRARIES})
    set_target_properties(prism_hydra_fold_edit_latency PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
endif()
# The edit-to-image latency of topology, points, transform, material value and added/removed mesh
# edits on a loaded stage on the CPU device (a measurement tool: one line per edit). With --check it
# tests the edit path: each edit updates a scene bank instead of rebuilding the scene, and transform,
# material value and visibility edits after a points edit convert no mesh (Catmull-Clark here, so a
# conversion would subdivide).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/edit_latency.cpp")
    add_executable(prism_hydra_edit_latency tests/hydra/edit_latency.cpp)
    target_include_directories(prism_hydra_edit_latency PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_edit_latency PRIVATE PrismRT::core usdImagingGL hd ${PXR_LIBRARIES})
    set_target_properties(prism_hydra_edit_latency PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    add_test(NAME prism_hydra_edit_path_cpu
        COMMAND prism_hydra_edit_latency "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda" /World/Camera
            --size 160 120 --spp 2 --repeats 1 --subdiv --check)
    set_tests_properties(prism_hydra_edit_path_cpu PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/edit_path/cache_cpu"
        TIMEOUT 600)
    # Dome edits faster than a snapshot build (a rotation or intensity drag): every finished lighting
    # build is shown, none is discarded, and a rotation keeps the dome's importance tables.
    foreach(_prism_dome_edit rotation intensity)
        add_test(NAME prism_hydra_dome_burst_${_prism_dome_edit}_cpu
            COMMAND prism_hydra_edit_latency "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/InOneWeekend.usda" /World/Camera
                --size 160 90 --spp 4 --dome-burst 20 --dome-interval 10 --dome-edit ${_prism_dome_edit} --check)
        set_tests_properties(prism_hydra_dome_burst_${_prism_dome_edit}_cpu PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/edit_path/cache_dome"
            TIMEOUT 600)
    endforeach()
    # A light edited with every frame from the session's first one on: the scene still shows.
    add_test(NAME prism_hydra_first_scene_light_edits_cpu
        COMMAND prism_hydra_edit_latency "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/InOneWeekend.usda" /World/Camera
            --size 160 90 --spp 4 --first-scene 20)
    set_tests_properties(prism_hydra_first_scene_light_edits_cpu PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/edit_path/cache_first_scene"
        TIMEOUT 600)
    # The same rotation burst on a GPU device: each lighting edit's preparation uploads only the lights
    # and the domes, and keeps the geometry, the other scene buffers, the dome's tables and the top level.
    foreach(_prism_dome_device vulkan metal)
        string(TOUPPER ${_prism_dome_device} _prism_dome_backend)
        if(NOT PRISM_ENABLE_${_prism_dome_backend})
            continue()
        endif()
        add_test(NAME prism_hydra_dome_burst_rotation_${_prism_dome_device}
            COMMAND prism_hydra_edit_latency "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/InOneWeekend.usda" /World/Camera
                --size 160 90 --spp 4 --dome-burst 20 --dome-interval 10 --dome-edit rotation
                --setting prism:device:type ${_prism_dome_device} --check --expect-device)
        set_tests_properties(prism_hydra_dome_burst_rotation_${_prism_dome_device} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/edit_path/cache_dome_${_prism_dome_device}"
            LABELS gpu RESOURCE_LOCK gpu
            TIMEOUT 600)
    endforeach()
endif()
# A host with a moving camera that records the frame timeline (a measurement tool), and the test of the
# recorded stages on the CPU device: their order, pictures and camera revisions.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/view_timeline.cpp")
    add_executable(prism_hydra_view_timeline tests/hydra/view_timeline.cpp)
    target_include_directories(prism_hydra_view_timeline PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_view_timeline PRIVATE
        PrismRT::core usdImagingGL garch hd ${PXR_LIBRARIES} OpenImageIO::OpenImageIO)
    if(WIN32)
        target_link_libraries(prism_hydra_view_timeline PRIVATE opengl32 user32 gdi32)
    endif()
    set_target_properties(prism_hydra_view_timeline PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    foreach(_prism_denoise none replace)
        add_test(NAME prism_hydra_view_timeline_${_prism_denoise}_cpu
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/view_timeline.py"
                $<TARGET_FILE:prism_hydra_view_timeline> "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda"
                /World/Camera $<TARGET_FILE:prism_compare_images> "${CMAKE_BINARY_DIR}/view_timeline"
                ${_prism_denoise})
        set_tests_properties(prism_hydra_view_timeline_${_prism_denoise}_cpu PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/view_timeline/cache"
            TIMEOUT 600)
    endforeach()
    # Previews that stay on the graphics card in an OpenGL window (prism:hydra:gpuPresentation): each
    # copy against the preview read back from the card, and the finished picture against the one with
    # the setting off. Then the setting and the device change during a movement.
    if((WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux") AND PRISM_ENABLE_VULKAN)
        foreach(_case copies fault_colour fault_depth fault_stale fault_late memory switch preparing lost selection)
            add_test(NAME prism_hydra_card_presentation_${_case}_vulkan
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/card_presentation.py"
                    $<TARGET_FILE:prism_hydra_view_timeline> "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda"
                    /World/Camera $<TARGET_FILE:prism_compare_images> "${CMAKE_BINARY_DIR}/card_presentation" ${_case})
            set_tests_properties(prism_hydra_card_presentation_${_case}_vulkan PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/card_presentation/cache"
                LABELS gpu RESOURCE_LOCK gpu SKIP_RETURN_CODE 77 TIMEOUT 900)
        endforeach()
        # The camera goes on moving on the CPU device.
        set_property(TEST prism_hydra_card_presentation_lost_vulkan APPEND PROPERTY ENVIRONMENT PRISM_GPU_STRICT=0)
    endif()
endif()
add_test(NAME prism_hydra_doc_examples
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/doc_examples.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/hydra_internals.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/stock_presentation_test.cpp")
# The same in programs that keep Hydra's own tasks (prism:hydra:nativeTasks off) and draw with HgiGL, without
# a display, or HgiMetal, without a window: UsdImagingGLEngine, HdxTaskController, and a program that asks
# the render buffers for their textures. Each picture against that of a program with the setting off.
set(_prism_stock_hgi)
set(_prism_stock_device vulkan)
set(_prism_stock_environment "${_prism_test_environment};PRISM_HYDRA_NATIVE_TASKS=0")
set(_prism_stock_parts pictures:engine pictures:controller pictures:own again:engine again:controller
    again:native selection:engine selection:controller outputs:engine outputs:controller changes:engine
    changes:controller others off faults:engine faults:own lost memory:engine memory:controller)
if((WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux") AND PRISM_ENABLE_VULKAN AND TARGET hgiGL)
    if(WIN32)
        set(_prism_stock_hgi opengl32 user32 gdi32 psapi)
    else()
        find_package(OpenGL COMPONENTS EGL OpenGL)
        if(TARGET OpenGL::EGL)
            set(_prism_stock_hgi OpenGL::EGL OpenGL::OpenGL)
        endif()
    endif()
elseif(PRISM_ENABLE_METAL AND TARGET hgiMetal)
    set(_prism_stock_hgi hgiMetal)
    set(_prism_stock_device metal)
    list(APPEND _prism_stock_environment PRISM_DISABLE_VULKAN=1)
    # The depth from the last preview to the finished picture, and draws without StartFrame.
    list(APPEND _prism_stock_parts settled:engine settled:controller settled:native unframed)
endif()
if(_prism_stock_hgi AND TARGET usdImagingGL)
    add_executable(prism_hydra_stock_presentation_test tests/hydra/stock_presentation_test.cpp)
    target_include_directories(prism_hydra_stock_presentation_test PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_stock_presentation_test PRIVATE
        usdImagingGL hdx hgi garch hd ${PXR_LIBRARIES} ${_prism_stock_hgi})
    set_target_properties(prism_hydra_stock_presentation_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    add_dependencies(prism_hydra_stock_presentation_test hdPrism)
    foreach(_part ${_prism_stock_parts})
        string(REPLACE ":" "_" _name "${_part}")
        add_test(NAME prism_hydra_stock_presentation_${_name}_${_prism_stock_device}
            COMMAND prism_hydra_stock_presentation_test ${_part}
                "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda" /World/Camera
                "${CMAKE_BINARY_DIR}/card_presentation/cache")
        set_tests_properties(prism_hydra_stock_presentation_${_name}_${_prism_stock_device} PROPERTIES
            ENVIRONMENT "${_prism_stock_environment}"
            LABELS gpu RESOURCE_LOCK gpu SKIP_RETURN_CODE 77 TIMEOUT 900)
    endforeach()
    # The camera goes on moving on the CPU device.
    set_property(TEST prism_hydra_stock_presentation_lost_${_prism_stock_device} APPEND PROPERTY
        ENVIRONMENT PRISM_GPU_SIMULATE_DEVICE_LOST=25 PRISM_GPU_STRICT=0)
endif()
# The same in viewports that draw with HgiMetal, without a window: moves, resizes, switches of the setting,
# the device and the renderer, a selection, two viewports, and faults of the copies.
if(PRISM_ENABLE_METAL AND TARGET hgiMetal)
    add_executable(prism_hydra_card_presentation_test tests/hydra/card_presentation_test.cpp)
    target_include_directories(prism_hydra_card_presentation_test PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_card_presentation_test PRIVATE usdImagingGL hd ${PXR_LIBRARIES})
    set_target_properties(prism_hydra_card_presentation_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    add_dependencies(prism_hydra_card_presentation_test hdPrism)
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/card_presentation")
    add_test(NAME prism_hydra_card_presentation_metal
        COMMAND prism_hydra_card_presentation_test metal
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda" /World/Camera
            "${CMAKE_BINARY_DIR}/card_presentation/metal.log" "${CMAKE_BINARY_DIR}/card_presentation/cache")
    set_tests_properties(prism_hydra_card_presentation_metal PROPERTIES TIMEOUT 900
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_HYDRA_NATIVE_TASKS=1;PRISM_TEST_PRESENTATION=1"
        LABELS gpu RESOURCE_LOCK gpu)
    # Depth uploads into HgiMetal's textures: the delegate's own must be exact, OpenUSD's are reported.
    set(_prism_metal_depth_sources tests/hydra/metal_depth_test.mm src/hydra/metal_depth.mm)
    set_source_files_properties(${_prism_metal_depth_sources} PROPERTIES
        LANGUAGE CXX COMPILE_FLAGS "-x objective-c++ -fobjc-arc")
    add_executable(prism_hydra_metal_depth_test ${_prism_metal_depth_sources})
    target_compile_definitions(prism_hydra_metal_depth_test PRIVATE PRISM_HAS_HGI_METAL=1)
    target_include_directories(prism_hydra_metal_depth_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src" ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_metal_depth_test PRIVATE
        hgiMetal hgi ${PXR_LIBRARIES} "-framework Metal" "-framework Foundation")
    add_test(NAME prism_hydra_metal_depth COMMAND prism_hydra_metal_depth_test)
    set_tests_properties(prism_hydra_metal_depth PROPERTIES TIMEOUT 120
        ENVIRONMENT "${_prism_test_environment}" LABELS gpu RESOURCE_LOCK gpu SKIP_RETURN_CODE 77)
endif()
# Materials follow incremental edits of an open session (value edit, texture connected and disconnected,
# topology): the image equals a fresh engine's after each edit. On Vulkan a structural edit plans a new
# material set and a replay of the edits finds its kernels in the shader cache; the callables run takes a
# callable per program.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/material_edit_test.cpp")
    add_executable(prism_hydra_material_edit tests/hydra/material_edit_test.cpp)
    target_include_directories(prism_hydra_material_edit PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_material_edit PRIVATE usdImagingGL hd ${PXR_LIBRARIES})
    set_target_properties(prism_hydra_material_edit PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    add_test(NAME prism_hydra_material_edit_cpu
        COMMAND prism_hydra_material_edit cpu "${CMAKE_CURRENT_SOURCE_DIR}/tests/obj/checker.png")
    set_tests_properties(prism_hydra_material_edit_cpu PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/material_edit/cache_cpu"
        TIMEOUT 900)
    # Ordinary materials in a process whose first stage reads a .mtlx file with a definition and materials.
    add_test(NAME prism_hydra_custom_surface_next_stage
        COMMAND prism_hydra_material_edit --after
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/custom_surface_material.usda"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/mis_rough_metal.usda")
    set_tests_properties(prism_hydra_custom_surface_next_stage PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/material_edit/cache_next_stage"
        TIMEOUT 300)
    if(PRISM_ENABLE_VULKAN)
        # The last argument: a hang guard on the warm relink, sized for a cold rebuild under load. On a CPU
        # implementation of Vulkan (lavapipe) the large kernels of these edits take over 8 GB of host memory.
        add_test(NAME prism_hydra_material_edit_vulkan
            COMMAND prism_hydra_material_edit vulkan "${CMAKE_CURRENT_SOURCE_DIR}/tests/obj/checker.png" 300)
        set_tests_properties(prism_hydra_material_edit_vulkan PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/material_edit/cache_vulkan"
            TIMEOUT 900)
        add_test(NAME prism_hydra_material_edit_callables_vulkan
            COMMAND prism_hydra_material_edit vulkan "${CMAKE_CURRENT_SOURCE_DIR}/tests/obj/checker.png" 300)
        set_tests_properties(prism_hydra_material_edit_callables_vulkan PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_VULKAN_CALLABLES=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/material_edit/cache_callables"
            TIMEOUT 900)
        # The interactive path from a cache that holds the scene's callables but no kernel.
        set(_dir "${CMAKE_BINARY_DIR}/material_edit/cache_background_kernel")
        add_test(NAME prism_hydra_background_kernel_vulkan_clear COMMAND ${CMAKE_COMMAND} -E rm -rf "${_dir}")
        add_test(NAME prism_hydra_background_kernel_vulkan_callables COMMAND prism_hydra_material_edit --callables)
        add_test(NAME prism_hydra_background_kernel_vulkan COMMAND prism_hydra_material_edit --background-kernel)
        set_tests_properties(prism_hydra_background_kernel_vulkan_clear PROPERTIES
            FIXTURES_SETUP prism_hydra_background_kernel_clear)
        set_tests_properties(prism_hydra_background_kernel_vulkan_callables PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_dir};PRISM_VULKAN_CALLABLES=1"
            FIXTURES_REQUIRED prism_hydra_background_kernel_clear FIXTURES_SETUP prism_hydra_background_kernel TIMEOUT 900)
        # The CPU preview never starts: its samples would depend on timing.
        set_tests_properties(prism_hydra_background_kernel_vulkan PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_dir};PRISM_GPU_PREPARATION_PREVIEW_DELAY_MS=600000"
            FIXTURES_REQUIRED prism_hydra_background_kernel TIMEOUT 1800)
    endif()
endif()
# Sphere batching keeps spheres whose materials read object space out of its batches, also after edits of an
# open session (a material gains an object-space node, a sphere is bound to such a material).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/sphere_batch_object_space_test.cpp")
    add_executable(prism_hydra_sphere_batch_object_space tests/hydra/sphere_batch_object_space_test.cpp)
    target_include_directories(prism_hydra_sphere_batch_object_space PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_sphere_batch_object_space PRIVATE usdImagingGL hd ${PXR_LIBRARIES})
    set_target_properties(prism_hydra_sphere_batch_object_space PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    add_test(NAME prism_hydra_sphere_batch_object_space COMMAND prism_hydra_sphere_batch_object_space)
    set_tests_properties(prism_hydra_sphere_batch_object_space PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/sphere_batch_object_space/cache"
        TIMEOUT 600)
endif()
# Edits of single meshes, transforms, meshes and materials added: each update's
# image equals a new delegate's of the same stage, bit for bit, on each device,
# up to rounding on Metal's shader converter path
# (on a GPU device the incremental scene builds keep the other prototypes).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/gpu_edit_equivalence_test.cpp")
    add_executable(prism_hydra_gpu_edit_equivalence tests/hydra/gpu_edit_equivalence_test.cpp)
    target_include_directories(prism_hydra_gpu_edit_equivalence PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_gpu_edit_equivalence PRIVATE usdImagingGL hd ${PXR_LIBRARIES})
    if(PRISM_ENABLE_METAL)
        target_link_libraries(prism_hydra_gpu_edit_equivalence PRIVATE PrismRT::core)
        target_compile_definitions(prism_hydra_gpu_edit_equivalence PRIVATE PRISM_TEST_METAL=1)
    endif()
    set_target_properties(prism_hydra_gpu_edit_equivalence PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    add_test(NAME prism_hydra_gpu_edit_equivalence_cpu COMMAND prism_hydra_gpu_edit_equivalence cpu)
    set_tests_properties(prism_hydra_gpu_edit_equivalence_cpu PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/gpu_edit_equivalence/cache_cpu"
        TIMEOUT 900)
    foreach(_device vulkan metal)
        string(TOUPPER "${_device}" _upper)
        if(PRISM_ENABLE_${_upper})
            add_test(NAME prism_hydra_gpu_edit_equivalence_${_device}
                COMMAND prism_hydra_gpu_edit_equivalence ${_device})
            set_tests_properties(prism_hydra_gpu_edit_equivalence_${_device} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/gpu_edit_equivalence/cache_${_device}"
                TIMEOUT 900)
        endif()
    endforeach()
endif()
# The same for curves: points, widths, topology, display colours, transforms,
# visibility, materials, curves that become valid, and prims that become or
# stop being curves.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/curves_edit_test.cpp")
    add_executable(prism_hydra_curves_edit tests/hydra/curves_edit_test.cpp)
    target_include_directories(prism_hydra_curves_edit PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_curves_edit PRIVATE usdImagingGL hd ${PXR_LIBRARIES})
    if(PRISM_ENABLE_METAL)
        target_link_libraries(prism_hydra_curves_edit PRIVATE PrismRT::core)
        target_compile_definitions(prism_hydra_curves_edit PRIVATE PRISM_TEST_METAL=1)
    endif()
    set_target_properties(prism_hydra_curves_edit PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    add_test(NAME prism_hydra_curves_edit_cpu COMMAND prism_hydra_curves_edit cpu)
    set_tests_properties(prism_hydra_curves_edit_cpu PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/curves_edit/cache_cpu"
        TIMEOUT 900)
    foreach(_device vulkan metal)
        string(TOUPPER "${_device}" _upper)
        if(PRISM_ENABLE_${_upper})
            add_test(NAME prism_hydra_curves_edit_${_device} COMMAND prism_hydra_curves_edit ${_device})
            set_tests_properties(prism_hydra_curves_edit_${_device} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/curves_edit/cache_${_device}"
                TIMEOUT 900)
        endif()
    endforeach()
endif()
# Edits of dispersive glass with the caustic pass: its light paths follow the
# Abbe number, the dispersion and the IOR; and a glass ball moved under a
# distant light, whose light paths start on the scene's box.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/dispersion_edit_test.cpp")
    add_executable(prism_hydra_dispersion_edit tests/hydra/dispersion_edit_test.cpp)
    target_include_directories(prism_hydra_dispersion_edit PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_dispersion_edit PRIVATE usdImagingGL hd ${PXR_LIBRARIES})
    if(PRISM_ENABLE_METAL)
        target_link_libraries(prism_hydra_dispersion_edit PRIVATE PrismRT::core)
        target_compile_definitions(prism_hydra_dispersion_edit PRIVATE PRISM_TEST_METAL=1)
    endif()
    set_target_properties(prism_hydra_dispersion_edit PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    set(_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/caustic_prism.usda")
    add_test(NAME prism_hydra_dispersion_edit_cpu COMMAND prism_hydra_dispersion_edit cpu "${_scene}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/caustic_sun.usda")
    set_tests_properties(prism_hydra_dispersion_edit_cpu PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/dispersion_edit/cache_cpu"
        TIMEOUT 900)
    foreach(_device vulkan metal)
        string(TOUPPER "${_device}" _upper)
        if(PRISM_ENABLE_${_upper})
            add_test(NAME prism_hydra_dispersion_edit_${_device}
                COMMAND prism_hydra_dispersion_edit ${_device} "${_scene}")
            set_tests_properties(prism_hydra_dispersion_edit_${_device} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/dispersion_edit/cache_${_device}"
                TIMEOUT 900)
        endif()
    endforeach()
endif()
# Edits of instancers whose prototypes hold lights (moves, invisibleIds, added
# instances, nested and native instances): the lights follow, and each update's
# image equals a new delegate's of the same stage, bit for bit, on each device.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/instanced_light_edit_test.cpp")
    add_executable(prism_hydra_instanced_light_edits tests/hydra/instanced_light_edit_test.cpp)
    target_include_directories(prism_hydra_instanced_light_edits PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_instanced_light_edits PRIVATE usdImagingGL hd ${PXR_LIBRARIES})
    set_target_properties(prism_hydra_instanced_light_edits PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    add_test(NAME prism_hydra_instanced_light_edits_cpu COMMAND prism_hydra_instanced_light_edits cpu)
    set_tests_properties(prism_hydra_instanced_light_edits_cpu PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/instanced_light_edits/cache_cpu"
        TIMEOUT 900)
    foreach(_device vulkan metal)
        string(TOUPPER "${_device}" _upper)
        if(PRISM_ENABLE_${_upper})
            add_test(NAME prism_hydra_instanced_light_edits_${_device}
                COMMAND prism_hydra_instanced_light_edits ${_device})
            set_tests_properties(prism_hydra_instanced_light_edits_${_device} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/instanced_light_edits/cache_${_device}"
                TIMEOUT 900)
        endif()
    endforeach()
endif()
# Random edits of many instances, some of which hold a light, and of linked lights: each update's
# image equals a new delegate's of the same stage, bit for bit, on each device.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/instanced_edit_fuzz_test.cpp")
    add_executable(prism_hydra_instanced_edit_fuzz tests/hydra/instanced_edit_fuzz_test.cpp)
    target_include_directories(prism_hydra_instanced_edit_fuzz PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_instanced_edit_fuzz PRIVATE usdImagingGL hd ${PXR_LIBRARIES})
    set_target_properties(prism_hydra_instanced_edit_fuzz PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    add_test(NAME prism_hydra_instanced_edit_fuzz_cpu COMMAND prism_hydra_instanced_edit_fuzz cpu 1000 40)
    set_tests_properties(prism_hydra_instanced_edit_fuzz_cpu PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/instanced_edit_fuzz/cache_cpu"
        TIMEOUT 900)
    foreach(_device vulkan metal)
        string(TOUPPER "${_device}" _upper)
        if(PRISM_ENABLE_${_upper})
            add_test(NAME prism_hydra_instanced_edit_fuzz_${_device}
                COMMAND prism_hydra_instanced_edit_fuzz ${_device} 1000 20)
            set_tests_properties(prism_hydra_instanced_edit_fuzz_${_device} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/instanced_edit_fuzz/cache_${_device}"
                TIMEOUT 900)
        endif()
    endforeach()
endif()
# Metal matches the CPU device on a scene with cutouts, a point light and a
# dome (next-event estimation over every light). A kernel that ends paths
# after the second light's connection darkens it far beyond the tolerance.
if(PRISM_ENABLE_METAL AND TARGET prism_compare_images)
    set(_prism_cutout_dir "${CMAKE_BINARY_DIR}/metal_cutout_shadows")
    set(_prism_cutout_args --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/gltf/loader_cutout_mix.gltf"
        --camera-position 0,1,6 --camera-target 0,0,0 --vfov 40 --width 160 --height 90 --spp 256
        --seed 0 --adaptive-threshold 0 --env-color 0.2,0.2,0.2)
    foreach(_device cpu metal)
        add_test(NAME prism_metal_cutout_shadows_${_device}
            COMMAND PrismRT ${_prism_cutout_args} --device ${_device}
                --output "${_prism_cutout_dir}/${_device}.exr")
        set_tests_properties(prism_metal_cutout_shadows_${_device} PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" FIXTURES_SETUP prism_metal_cutout_shadows LABELS gpu)
    endforeach()
    add_test(NAME prism_metal_cutout_shadows_match
        COMMAND prism_compare_images "${_prism_cutout_dir}/cpu.exr" "${_prism_cutout_dir}/metal.exr"
            --tolerance 0.03 --mean-tolerance 0.01)
    set_tests_properties(prism_metal_cutout_shadows_match PROPERTIES
        FIXTURES_REQUIRED prism_metal_cutout_shadows LABELS gpu)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/render_settings_test.cpp")
    # UsdRender settings, products and vars (docs/hydra.md).
    add_executable(prism_render_settings_test tests/hydra/render_settings_test.cpp)
    target_include_directories(prism_render_settings_test PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_render_settings_test PRIVATE
        PrismRT::core usdImagingGL hd ${PXR_LIBRARIES} OpenImageIO::OpenImageIO)
    set_target_properties(prism_render_settings_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    add_test(NAME prism_render_settings_test
        COMMAND prism_render_settings_test --unit "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures"
            "${CMAKE_BINARY_DIR}/render_settings")
    add_test(NAME prism_render_settings_hydra_test
        COMMAND prism_render_settings_test --hydra "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures")
    # Switching the manifold NEE, the caustic pass or the pixel filter reaches the device.
    add_test(NAME prism_render_settings_mode_toggle_test
        COMMAND prism_render_settings_test --mode-toggle "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures")
    add_test(NAME prism_output_attributes_test
        COMMAND prism_render_settings_test --output-attributes "${CMAKE_BINARY_DIR}/output_attributes")
    add_test(NAME prism_output_attributes_products_test
        COMMAND prism_render_settings_test --product-attributes "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures")
    set_tests_properties(prism_output_attributes_test prism_output_attributes_products_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
    set_tests_properties(prism_render_settings_test prism_render_settings_hydra_test
        prism_render_settings_mode_toggle_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
endif()
# The cache policy's settings: the delegate's descriptors, a host's values, and
# a scene's RenderSettings prim that cannot set them (docs/caches.md).
add_executable(prism_hydra_cache_settings_test tests/hydra/cache_settings_test.cpp)
target_include_directories(prism_hydra_cache_settings_test PRIVATE ${PXR_INCLUDE_DIRS})
target_link_libraries(prism_hydra_cache_settings_test PRIVATE
    PrismRT::core usdImagingGL hd ${PXR_LIBRARIES})
set_target_properties(prism_hydra_cache_settings_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
# The exit status decides (no PASS_REGULAR_EXPRESSION, which would mask a
# crash during teardown or exit): 0 only when every check passed.
add_test(NAME prism_hydra_cache_settings_test
    COMMAND prism_hydra_cache_settings_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures")
set_tests_properties(prism_hydra_cache_settings_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/hydra/cache_settings_cache")
add_executable(prism_hydra_ext_computation_test
    tests/hydra/ext_computation_test.cpp)
target_include_directories(prism_hydra_ext_computation_test PRIVATE ${PXR_INCLUDE_DIRS})
target_link_libraries(prism_hydra_ext_computation_test PRIVATE hd hdsi usdImaging ${PXR_LIBRARIES})
add_test(NAME prism_hydra_ext_computation_test COMMAND prism_hydra_ext_computation_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/skinned.usda")
set_tests_properties(prism_hydra_ext_computation_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment}")

add_executable(prism_hydra_pass_camera_test tests/hydra/pass_camera_test.cpp)
target_include_directories(prism_hydra_pass_camera_test PRIVATE ${PXR_INCLUDE_DIRS})
target_link_libraries(prism_hydra_pass_camera_test PRIVATE PrismRT::core hd usdImagingGL ${PXR_LIBRARIES})
add_test(NAME prism_hydra_pass_camera_test COMMAND prism_hydra_pass_camera_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/parity.usda")
set_tests_properties(prism_hydra_pass_camera_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment}")

# hdPrism in a third-party Hydra 1 host (HdRenderIndex, HdxTaskController,
# HdEngine; docs/hydra_internals.md, "Third-party hosts"). CPU device except the
# Vulkan Stop latency.
add_executable(prism_hydra_host_contract_test tests/hydra/host_contract_test.cpp
    src/hydra/implicit_mesh_scene_index.cpp)
prism_enable_long_paths(prism_hydra_host_contract_test)
target_include_directories(prism_hydra_host_contract_test PRIVATE ${PXR_INCLUDE_DIRS})
target_compile_definitions(prism_hydra_host_contract_test PRIVATE PRISM_EXPECTED_VERSION="${PRISM_VERSION_STRING}")
target_link_libraries(prism_hydra_host_contract_test PRIVATE
    PrismRT::core hd hdx hdsi usdImaging ${PXR_LIBRARIES} OpenImageIO::OpenImageIO TBB::tbb
    $<$<PLATFORM_ID:Windows>:psapi>)
set_target_properties(prism_hydra_host_contract_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
set(_prism_host_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/host_contract.usda")
add_dependencies(prism_hydra_host_contract_test hdPrism)
set(_prism_host_env ${_prism_test_environment} "PRISM_DISABLE_VULKAN=1")
foreach(_mode alpha settings-before-index converge-without-execute repeated-execute
        preview-wait two-delegates create-destroy quiet-lights cpu-presentation)
    string(REPLACE "-" "_" _name "${_mode}")
    add_test(NAME prism_hydra_host_${_name}
        COMMAND prism_hydra_host_contract_test ${_mode} "${_prism_host_scene}")
    set_tests_properties(prism_hydra_host_${_name} PROPERTIES ENVIRONMENT "${_prism_host_env}")
endforeach()
# Skipped where no preview takes a time that is waited for.
set_tests_properties(prism_hydra_host_preview_wait PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME prism_hydra_host_working_spaces
    COMMAND prism_hydra_host_contract_test working-spaces
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/color_management.usda")
add_test(NAME prism_hydra_host_textures
    COMMAND prism_hydra_host_contract_test textures "${CMAKE_BINARY_DIR}/hydra/host_textures")
add_test(NAME prism_hydra_host_stop_latency_cpu
    COMMAND prism_hydra_host_contract_test stop-latency "${_prism_host_scene}"
        /World/Camera cpu 1024 1024 10 150 1000)
set_tests_properties(prism_hydra_host_working_spaces prism_hydra_host_textures
    prism_hydra_host_stop_latency_cpu PROPERTIES ENVIRONMENT "${_prism_host_env}")
# HdResourceRegistry::ReloadResource of one texture: each spelling a host may
# pass, a dome's texture, and the same edit without the call (it stays unseen).
set(_prism_reload_cases material:forward material:resolved material:none dome:forward dome:none)
# Backslash is a path separator only on Windows.
if(WIN32)
    list(APPEND _prism_reload_cases material:backslash)
endif()
# Another case names the same file only on a case-insensitive file system.
if(WIN32 OR APPLE)
    list(APPEND _prism_reload_cases material:lowercase)
endif()
foreach(_case IN LISTS _prism_reload_cases)
    string(REPLACE ":" ";" _parts "${_case}")
    list(GET _parts 0 _target)
    list(GET _parts 1 _spelling)
    add_test(NAME prism_hydra_host_texture_reload_${_target}_${_spelling}
        COMMAND prism_hydra_host_contract_test texture-reload
            "${CMAKE_BINARY_DIR}/hydra/texture_reload_${_target}_${_spelling}" ${_target} ${_spelling})
    set_tests_properties(prism_hydra_host_texture_reload_${_target}_${_spelling}
        PROPERTIES ENVIRONMENT "${_prism_host_env};PRISM_DEVICE=cpu")
endforeach()
# Instancers and the plugin's scene filters in a host's own render index.
add_test(NAME prism_hydra_host_instancers
    COMMAND prism_hydra_host_contract_test instancers
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/instances.usda" /World/Camera)
add_test(NAME prism_hydra_host_filters_implicit
    COMMAND prism_hydra_host_contract_test filters
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/implicit_surfaces.usda" /World/Camera)
add_test(NAME prism_hydra_host_filters_linking
    COMMAND prism_hydra_host_contract_test filters
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/linking.usda" /World/Camera)
set_tests_properties(prism_hydra_host_instancers prism_hydra_host_filters_implicit
    prism_hydra_host_filters_linking PROPERTIES ENVIRONMENT "${_prism_host_env}")
# The scene filters as the renderer's scene index plugins: their order, one
# application by a host's render index or by the delegate, and the same image
# on the scene-index path with or without the host applying them.
add_test(NAME prism_hydra_host_scene_filter_plugins
    COMMAND prism_hydra_host_contract_test scene-filter-plugins "${_prism_host_scene}")
set_tests_properties(prism_hydra_host_scene_filter_plugins PROPERTIES ENVIRONMENT "${_prism_host_env}")
foreach(_scene implicit_surfaces linking)
    add_test(NAME prism_hydra_host_scene_index_filters_${_scene}
        COMMAND prism_hydra_host_contract_test scene-index-filters
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_scene}.usda" /World/Camera)
    set_tests_properties(prism_hydra_host_scene_index_filters_${_scene} PROPERTIES ENVIRONMENT "${_prism_host_env}")
endforeach()
# The backdrop from a RenderSettings prim, against a host that sets it.
add_test(NAME prism_hydra_host_authored_backdrop
    COMMAND prism_hydra_host_contract_test authored-backdrop "${_prism_host_scene}")
set_tests_properties(prism_hydra_host_authored_backdrop PROPERTIES ENVIRONMENT "${_prism_host_env}")
# A delegate's settings version and pause and stop states.
add_test(NAME prism_hydra_host_delegate_state COMMAND prism_hydra_host_contract_test delegate-state)
set_tests_properties(prism_hydra_host_delegate_state PROPERTIES ENVIRONMENT "${_prism_host_env}")
# A switch of AOVs keeps the prepared scene, in both kinds of host.
add_executable(prism_hydra_aov_switch_test tests/hydra/aov_switch_test.cpp)
target_include_directories(prism_hydra_aov_switch_test PRIVATE ${PXR_INCLUDE_DIRS})
target_link_libraries(prism_hydra_aov_switch_test PRIVATE usdImagingGL usdImaging hdx hd ${PXR_LIBRARIES})
set_target_properties(prism_hydra_aov_switch_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
add_dependencies(prism_hydra_aov_switch_test hdPrism)
foreach(_host engine classic)
    add_test(NAME prism_hydra_aov_switch_${_host} COMMAND prism_hydra_aov_switch_test ${_host})
    set_tests_properties(prism_hydra_aov_switch_${_host} PROPERTIES ENVIRONMENT "${_prism_host_env}")
endforeach()
# A free camera whose far plane its projection matrix cannot hold, with and without a framing.
add_executable(prism_hydra_framed_camera_test tests/hydra/framed_camera_test.cpp)
target_include_directories(prism_hydra_framed_camera_test PRIVATE ${PXR_INCLUDE_DIRS})
target_link_libraries(prism_hydra_framed_camera_test PRIVATE PrismRT::core usdImagingGL usdImaging hdx hd ${PXR_LIBRARIES})
set_target_properties(prism_hydra_framed_camera_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
add_dependencies(prism_hydra_framed_camera_test hdPrism)
foreach(_part pass engine controller)
    add_test(NAME prism_hydra_framed_camera_${_part} COMMAND prism_hydra_framed_camera_test ${_part}
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/parity.usda")
    set_tests_properties(prism_hydra_framed_camera_${_part} PROPERTIES ENVIRONMENT "${_prism_host_env}")
endforeach()
# The scene-index path's task switch (prism:hydra:nativeTasks): tasks created
# with it off stay the stock ones; with it on, Prism's pick task or the host's
# stock one, switched between frames.
add_test(NAME prism_hydra_host_scene_index_tasks
    COMMAND prism_hydra_host_contract_test scene-index-tasks "${_prism_host_scene}")
set_tests_properties(prism_hydra_host_scene_index_tasks PROPERTIES ENVIRONMENT "${_prism_host_env}")
# With the usdview launchers' PRISM_HYDRA_NATIVE_TASKS=1, Prism's tasks run
# from the start.
add_test(NAME prism_hydra_host_scene_index_tasks_launcher
    COMMAND prism_hydra_host_contract_test scene-index-tasks "${_prism_host_scene}" launcher)
set_tests_properties(prism_hydra_host_scene_index_tasks_launcher PROPERTIES ENVIRONMENT
    "${_prism_host_env};PRISM_HYDRA_NATIVE_TASKS=1")
# Hydra's stock pick and selection tasks on the delegate's id AOVs, in a
# classic host and on the scene-index path, prism:hydra:nativeTasks off and on,
# where PrismRT's selection task draws the same highlight.
foreach(_host classic scene-index)
    string(REPLACE "-" "_" _host_name "${_host}")
    add_test(NAME prism_hydra_host_pick_selection_${_host_name}
        COMMAND prism_hydra_host_contract_test pick-selection
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/pick_selection.usda" ${_host})
    set_tests_properties(prism_hydra_host_pick_selection_${_host_name} PROPERTIES ENVIRONMENT "${_prism_host_env}")
endforeach()
# A host that maps the colour AOV during a pass sees the pass's finished tiles.
add_test(NAME prism_hydra_host_tile_progress
    COMMAND prism_hydra_host_contract_test tile-progress "${_prism_host_scene}")
set_tests_properties(prism_hydra_host_tile_progress PROPERTIES ENVIRONMENT "${_prism_host_env}")
# The imageRevision statistic changes with every change of the mapped AOVs.
add_test(NAME prism_hydra_host_image_revision
    COMMAND prism_hydra_host_contract_test image-revision "${_prism_host_scene}")
set_tests_properties(prism_hydra_host_image_revision PROPERTIES ENVIRONMENT "${_prism_host_env}")
# The colour AOV a host maps is the denoised colour with the denoiser on.
if(PRISM_ENABLE_OIDN)
    add_test(NAME prism_hydra_host_denoised_color
        COMMAND prism_hydra_host_contract_test denoised-color "${_prism_host_scene}")
    set_tests_properties(prism_hydra_host_denoised_color PROPERTIES ENVIRONMENT "${_prism_host_env}")
endif()
# Deleting the delegate while it prepares (cold caches: material and
# shader compiles) returns within a second.
add_test(NAME prism_hydra_host_teardown_preparing_cpu
    COMMAND prism_hydra_host_contract_test teardown-preparing
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/preview_parity.usda" /World/Camera cpu 600 1000)
set_tests_properties(prism_hydra_host_teardown_preparing_cpu PROPERTIES ENVIRONMENT
    "${_prism_host_env};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/hydra/teardown_cache_cpu")
# They measure the time a stop and a teardown take: alone, so that other
# tests do not slow them.
set_tests_properties(prism_hydra_host_stop_latency_cpu prism_hydra_host_teardown_preparing_cpu PROPERTIES
    RUN_SERIAL TRUE)
# A process that exits right after such a delete exits cleanly and soon
# (src/core/exit_guard.h): while the material pre-warm runs (no materials),
# and while a conversion job the teardown left running compiles a material.
add_test(NAME prism_hydra_host_exit_preparing_cpu
    COMMAND prism_hydra_host_contract_test exit-preparing "${_prism_host_scene}")
set_tests_properties(prism_hydra_host_exit_preparing_cpu PROPERTIES ENVIRONMENT
    "${_prism_host_env};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/hydra/teardown_cache_exit_cpu")
add_test(NAME prism_hydra_host_exit_converting_cpu
    COMMAND prism_hydra_host_contract_test exit-preparing
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/preview_parity.usda")
set_tests_properties(prism_hydra_host_exit_converting_cpu PROPERTIES ENVIRONMENT
    "${_prism_host_env};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/hydra/teardown_cache_exit_converting_cpu")
# A process that exits without deleting its delegate does so as well: some
# milliseconds into a load, and while it renders, is paused or is done.
foreach(_moment 0 100 200 500 1000 rendering paused converged)
    set(_exit_scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/InOneWeekend.usda")
    if(NOT _moment MATCHES "^[0-9]+$")
        set(_exit_scene "${_prism_host_scene}")
    endif()
    add_test(NAME prism_hydra_host_exit_live_${_moment}_cpu
        COMMAND prism_hydra_host_contract_test exit-live "${_exit_scene}" /World/Camera ${_moment})
    set_tests_properties(prism_hydra_host_exit_live_${_moment}_cpu PROPERTIES TIMEOUT 120 ENVIRONMENT
        "${_prism_host_env};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/hydra/teardown_cache_exit_live_${_moment}")
endforeach()
if(PRISM_ENABLE_VULKAN)
    add_test(NAME prism_hydra_host_teardown_preparing_vulkan
        COMMAND prism_hydra_host_contract_test teardown-preparing
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/preview_parity.usda" /World/Camera vulkan 1500 1000)
    set_tests_properties(prism_hydra_host_teardown_preparing_vulkan PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/hydra/teardown_cache_vulkan"
        LABELS gpu RESOURCE_LOCK gpu TIMEOUT 600)
    add_test(NAME prism_hydra_host_stop_latency_vulkan
        COMMAND prism_hydra_host_contract_test stop-latency "${_prism_host_scene}"
            /World/Camera vulkan 256 256 10 250 1000)
    set_tests_properties(prism_hydra_host_stop_latency_vulkan PROPERTIES
        ENVIRONMENT "${_prism_test_environment}")
    # Background teardown of the Vulkan device:
    # deleting a delegate whose CPU preview renders while the device
    # compiles its kernel returns within 250 ms, a delegate created beside
    # that teardown renders like a second one, and the process exits while
    # a teardown runs. Every driver compile stretched to 4 s, or (cold)
    # real compiles of shaders salted per delegate in an emptied cache,
    # torn down 4.5 s into the preview (past DXC, in the driver's compile).
    add_test(NAME prism_hydra_host_teardown_compiling_vulkan
        COMMAND prism_hydra_host_contract_test teardown-compiling "${_prism_host_scene}" /World/Camera 250)
    set_tests_properties(prism_hydra_host_teardown_compiling_vulkan PROPERTIES ENVIRONMENT
        "${_prism_test_environment};PRISM_TEST_CACHE_DIR=${CMAKE_BINARY_DIR}/hydra/teardown_cache_compiling;PRISM_TEST_VULKAN_DRIVER_DELAY_MS=4000;PRISM_GPU_PREPARATION_PREVIEW_DELAY_MS=0")
    add_test(NAME prism_hydra_host_teardown_compiling_cold_vulkan
        COMMAND prism_hydra_host_contract_test teardown-compiling "${_prism_host_scene}" /World/Camera 250 4500)
    set_tests_properties(prism_hydra_host_teardown_compiling_cold_vulkan PROPERTIES ENVIRONMENT
        "${_prism_test_environment};PRISM_TEST_CACHE_DIR=${CMAKE_BINARY_DIR}/hydra/teardown_cache_cold;PRISM_TEST_RANDOM_SHADER_SALT=1;PRISM_GPU_PREPARATION_PREVIEW_DELAY_MS=0")
    # Deleting a delegate while its Vulkan device is being created (every
    # creation stretched to 3 s, then real ones) returns within 500 ms;
    # the creation ends on a teardown thread, which the exit waits for.
    add_test(NAME prism_hydra_host_teardown_creating_vulkan
        COMMAND prism_hydra_host_contract_test teardown-creating "${_prism_host_scene}" /World/Camera 500)
    set_tests_properties(prism_hydra_host_teardown_creating_vulkan PROPERTIES ENVIRONMENT
        "${_prism_test_environment};PRISM_GPU_PREPARATION_PREVIEW_DELAY_MS=0"
        LABELS gpu RESOURCE_LOCK gpu TIMEOUT 600)
    # A process that exits while an abandoned creation runs waits for it
    # before the exit handlers run (src/core/exit_guard.h; the driver would
    # use libraries whose handlers have freed their state).
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME prism_hydra_host_exit_creating_vulkan
            COMMAND prism_hydra_host_contract_test exit-creating "${_prism_host_scene}" /World/Camera)
        set_tests_properties(prism_hydra_host_exit_creating_vulkan PROPERTIES ENVIRONMENT
            "${_prism_test_environment};PRISM_GPU_PREPARATION_PREVIEW_DELAY_MS=0"
            LABELS gpu RESOURCE_LOCK gpu TIMEOUT 120)
    endif()
    # A process that exits without deleting its delegate waits for the
    # driver's compile of the kernel (stretched to 4 s), with and without a
    # render, and exits while the device renders.
    foreach(_moment compiling stopped rendering)
        add_test(NAME prism_hydra_host_exit_live_${_moment}_vulkan
            COMMAND prism_hydra_host_contract_test exit-live "${_prism_host_scene}" /World/Camera ${_moment} vulkan)
        set_tests_properties(prism_hydra_host_exit_live_${_moment}_vulkan PROPERTIES ENVIRONMENT
            "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/hydra/teardown_cache_exit_live_${_moment}_vulkan;PRISM_VULKAN_CALLABLES=0;PRISM_TEST_VULKAN_DRIVER_DELAY_MS=4000;PRISM_GPU_PREPARATION_PREVIEW_DELAY_MS=0"
            LABELS gpu RESOURCE_LOCK gpu TIMEOUT 600)
    endforeach()
    # Rapid create/destroy on Vulkan (every other delegate created beside
    # the previous device's teardown), under the validation layer where
    # the Vulkan SDK has it: the layer must load, and report no error.
    set(_prism_create_destroy_vulkan_env "${_prism_test_environment}")
    if(WIN32 AND DEFINED ENV{VULKAN_SDK} AND EXISTS "$ENV{VULKAN_SDK}/Bin/VkLayer_khronos_validation.json")
        list(APPEND _prism_create_destroy_vulkan_env "VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation"
            "PRISM_TEST_REQUIRE_VALIDATION_LAYER=1")
    endif()
    add_test(NAME prism_hydra_host_create_destroy_vulkan
        COMMAND prism_hydra_host_contract_test create-destroy "${_prism_host_scene}" 12 vulkan)
    set_tests_properties(prism_hydra_host_create_destroy_vulkan PROPERTIES
        ENVIRONMENT "${_prism_create_destroy_vulkan_env}"
        FAIL_REGULAR_EXPRESSION "Validation Error|VUID-")
endif()

add_executable(prism_hydra_pick_bounds_test tests/hydra/pick_bounds_test.cpp)
target_link_libraries(prism_hydra_pick_bounds_test PRIVATE PrismRT::core)
add_test(NAME prism_hydra_pick_bounds_test COMMAND prism_hydra_pick_bounds_test)
set_tests_properties(prism_hydra_pick_bounds_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment}")

add_executable(prism_hydra_environment_cache_test tests/hydra/environment_cache_test.cpp)
target_link_libraries(prism_hydra_environment_cache_test PRIVATE PrismRT::core)
add_test(NAME prism_hydra_environment_cache_test COMMAND prism_hydra_environment_cache_test)
set_tests_properties(prism_hydra_environment_cache_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment}")

add_executable(prism_hydra_fallback_material_test
    tests/hydra/fallback_material_test.cpp)
target_link_libraries(prism_hydra_fallback_material_test PRIVATE PrismRT::core)
add_test(NAME prism_hydra_fallback_material_test
    COMMAND prism_hydra_fallback_material_test)
set_tests_properties(prism_hydra_fallback_material_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment}")

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/materials_test.cpp")
    add_executable(prism_hydra_materials_test
        tests/hydra/materials_test.cpp)
    target_link_libraries(prism_hydra_materials_test PRIVATE PrismRT::core ${PXR_LIBRARIES})
    add_test(NAME prism_hydra_materials_test COMMAND prism_hydra_materials_test)
    set_tests_properties(prism_hydra_materials_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
    # The cycle check in hdMtlx's conversion, chosen once per process.
    add_test(NAME prism_hydra_materials_cyclic_hdmtlx_test
        COMMAND prism_hydra_materials_test --cyclic-only)
    set_tests_properties(prism_hydra_materials_cyclic_hdmtlx_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_MATERIAL_CONVERSION=hdmtlx")
    # Renderers in other working spaces or with another SSS fallback get
    # their own materials from the shared caches.
    add_executable(prism_material_identity_test tests/hydra/material_identity_test.cpp)
    target_link_libraries(prism_material_identity_test PRIVATE PrismRT::core ${PXR_LIBRARIES})
    add_test(NAME prism_material_identity_test COMMAND prism_material_identity_test)
    set_tests_properties(prism_material_identity_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
        SKIP_RETURN_CODE 77)
    # A preparation that does not publish its conversion releases the
    # conversion ticket: identical networks that fail, or that the compiled
    # cache answers, never leave a batch waiting (the test's own watchdog
    # fails it after 30 s).
    add_executable(prism_material_ticket_test tests/hydra/material_ticket_test.cpp)
    target_link_libraries(prism_material_ticket_test PRIVATE PrismRT::core ${PXR_LIBRARIES})
    foreach(_mode cyclic cache-hit)
        string(REPLACE "-" "_" _name "${_mode}")
        add_test(NAME prism_material_ticket_${_name}_test COMMAND prism_material_ticket_test --${_mode})
        set_tests_properties(prism_material_ticket_${_name}_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
            SKIP_RETURN_CODE 77 TIMEOUT 120)
    endforeach()
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/selection_filter_test.cpp")
    add_executable(prism_hydra_selection_filter_test
        tests/hydra/selection_filter_test.cpp
        src/hydra/transport_filter.cpp
        src/hydra/index_rprims.cpp)
    target_include_directories(prism_hydra_selection_filter_test PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_selection_filter_test PRIVATE
        PrismRT::core hd hdx ${PXR_LIBRARIES})
    set_target_properties(prism_hydra_selection_filter_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    add_test(NAME prism_hydra_selection_filter_test COMMAND prism_hydra_selection_filter_test)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/scene_bridge_test.cpp")
    add_executable(prism_hydra_scene_bridge_test
        tests/hydra/scene_bridge_test.cpp
        tests/hydra/double_primvar_integration_test.cpp
        tests/hydra/fallback_opacity_integration_test.cpp
        tests/hydra/geometric_aov_integration_test.cpp
        tests/hydra/snapshot_scaling_test.cpp
        tests/hydra/snapshot_counts_test.cpp
        tests/hydra/task_delegate_settings_test.cpp
        tests/hydra/host_settings_precedence_test.cpp
        tests/hydra/coverage_integration_test.cpp
        tests/hydra/backdrop_light_bounce_test.cpp
        tests/hydra/shadow_catcher_edit_test.cpp
        tests/hydra/first_scene_edit_test.cpp
        tests/hydra/transparent_background_edit_test.cpp
        tests/hydra/picking_integration_test.cpp
        tests/hydra/environment_cache_integration_test.cpp
        tests/hydra/visibility_retention_test.cpp
        tests/hydra/dependency_updates_test.cpp
        tests/hydra/structural_updates_test.cpp
        tests/hydra/hash_order_test.cpp
        tests/hydra/shared_tangents_edit_test.cpp
        tests/hydra/subset_displacement_edit_test.cpp
        tests/hydra/shared_tangents_eviction_test.cpp
        tests/hydra/gpu_buffer_limit_test.cpp
        tests/hydra/stale_buffers_test.cpp
        tests/hydra/host_stats_test.cpp
        tests/hydra/preview_mode_test.cpp
        tests/hydra/preview_publication_test.cpp
        tests/hydra/preview_wait_test.cpp
        tests/hydra/edit_previews_test.cpp
        tests/hydra/type_change_test.cpp
        tests/hydra/accumulation_integration_test.cpp
        tests/hydra/adaptive_publication_integration_test.cpp
    tests/hydra/progressive_integration_test.cpp
        tests/hydra/progress_status_test.cpp
        tests/hydra/gpu_preparation_preview_test.cpp
        tests/hydra/host_thread_priority_test.cpp
        tests/hydra/placement_check.cpp
        tests/hydra/volume_updates_test.cpp
        # The delegate's sources, as hdPrism compiled them (src/hydra/CMakeLists.txt).
        $<TARGET_OBJECTS:prism_hydra_objects>)
    target_sources(prism_hydra_scene_bridge_test PRIVATE
        tests/hydra/multisampled_presentation_test.cpp
        tests/contract/contract_dump.cpp
        src/cli/cli_options.cpp src/cli/cache_commands.cpp src/cli/clear_cache.cpp)
    target_include_directories(prism_hydra_scene_bridge_test PRIVATE ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_hydra_scene_bridge_test PRIVATE
        PrismRT::core hd hdx ${PXR_LIBRARIES})
    set_target_properties(prism_hydra_scene_bridge_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
    add_test(NAME prism_hydra_scene_bridge_test COMMAND prism_hydra_scene_bridge_test)
    # The delegate's settings: the descriptor list against the settings
    # table, authored values, and the warning for an attribute no setting
    # uses. No render device opens.
    add_test(NAME prism_hydra_authored_settings_test COMMAND prism_hydra_scene_bridge_test authored-settings)
    set_tests_properties(prism_hydra_authored_settings_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
    # The backdrop's light bounce changed in a live view.
    add_test(NAME prism_hydra_backdrop_light_bounce_test
        COMMAND prism_hydra_scene_bridge_test backdrop-light-bounce)
    set_tests_properties(prism_hydra_backdrop_light_bounce_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
    # The shadow catcher primvar changed in a live view.
    add_test(NAME prism_hydra_shadow_catcher_edit_test
        COMMAND prism_hydra_scene_bridge_test shadow-catcher-edit)
    set_tests_properties(prism_hydra_shadow_catcher_edit_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
    # Lights, settings and render tags that change while the first scene is prepared.
    add_test(NAME prism_hydra_first_scene_edit_test
        COMMAND prism_hydra_scene_bridge_test first-scene-edits)
    set_tests_properties(prism_hydra_first_scene_edit_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
    # The transparent background changed in a live view.
    add_test(NAME prism_hydra_transparent_background_edit_test
        COMMAND prism_hydra_scene_bridge_test transparent-background-edit)
    set_tests_properties(prism_hydra_transparent_background_edit_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
    # A host's renderer settings against the active render settings prim's.
    add_test(NAME prism_hydra_host_settings_precedence_test
        COMMAND prism_hydra_scene_bridge_test host-settings-precedence)
    set_tests_properties(prism_hydra_host_settings_precedence_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu")
    # The usdview extension's render settings window, offscreen, built from
    # the delegate's full settings list; no render device opens. Skipped
    # (77) when usdview's Python modules or Qt are not importable.
    if(Python3_EXECUTABLE)
        set(_prism_usdview_test_environment "${_prism_test_environment}" "PYTHONPATH=${PRISM_USD_ROOT}/lib/python"
            "PRISM_DISABLE_VULKAN=1" "QT_QPA_PLATFORM=offscreen")
        # The usdview extension keeps usdview's saved colour correction and
        # default dome light unless the launchers' variables name a state.
        add_test(NAME prism_usdview_preferences_test
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/test_usdview_preferences.py")
        set_tests_properties(prism_usdview_preferences_test PROPERTIES SKIP_RETURN_CODE 77
            ENVIRONMENT "${_prism_usdview_test_environment}")
        add_test(NAME prism_usdview_settings_panel_test
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/test_usdview_settings_panel.py"
                $<TARGET_FILE:prism_hydra_scene_bridge_test>)
        set_tests_properties(prism_usdview_settings_panel_test PROPERTIES SKIP_RETURN_CODE 77
            ENVIRONMENT "${_prism_usdview_test_environment};PRISM_PIXEL_FILTER=")
        # The Houdini dialog scripts (tools/houdini_plugins) match the descriptors and
        # are what tools/generate_houdini_settings.py writes from them.
        add_test(NAME prism_houdini_settings_test
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/test_houdini_settings.py"
                $<TARGET_FILE:prism_hydra_scene_bridge_test>)
        add_test(NAME prism_houdini_settings_sync_test
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_houdini_settings.py"
                --dump $<TARGET_FILE:prism_hydra_scene_bridge_test> --check)
        set_tests_properties(prism_houdini_settings_test prism_houdini_settings_sync_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_PIXEL_FILTER=")
    endif()
    set_tests_properties(prism_hydra_scene_bridge_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
    # Converged pixels keep their values in every published buffer while a
    # host maps the buffers (usdview), on the CPU and on Vulkan.
    # The progress statistics check alone: it is the quick way to repeat
    # the load counters and phase reports.
    add_test(NAME prism_hydra_progress_status
        COMMAND prism_hydra_scene_bridge_test progress-status)
    set_tests_properties(prism_hydra_progress_status PROPERTIES
        ENVIRONMENT "${_prism_test_environment}")
    # Edits give the same image whatever the hash order of the edited
    # paths (placement updates, structural additions), on the CPU.
    add_test(NAME prism_hydra_hash_order
        COMMAND prism_hydra_scene_bridge_test hash-order)
    set_tests_properties(prism_hydra_hash_order PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
    # A default dome (usdview's) whose texture does not resolve or cannot be
    # read: a white dome, warned once, on the CPU.
    add_test(NAME prism_hydra_default_dome_texture
        COMMAND prism_hydra_scene_bridge_test default-dome-texture)
    set_tests_properties(prism_hydra_default_dome_texture PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
    # Prims that change type (mesh, sphere, unsupported), plain and
    # instanced, and full rebuilds over pooled spheres, on the CPU.
    add_test(NAME prism_hydra_type_change
        COMMAND prism_hydra_scene_bridge_test type-change 3)
    set_tests_properties(prism_hydra_type_change PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
    # Added, removed and renamed prims, and the edits replayed with them, against
    # a new build of the same scene, on the CPU.
    add_test(NAME prism_hydra_structural_updates
        COMMAND prism_hydra_scene_bridge_test structural-updates)
    set_tests_properties(prism_hydra_structural_updates PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DEVICE=cpu")
    # prism:materials:mediaUnits: PRISM_MEDIA_UNITS > scene, settings over it (the variable unset and set).
    add_test(NAME prism_hydra_media_units_setting COMMAND prism_hydra_scene_bridge_test media-units-setting)
    set_tests_properties(prism_hydra_media_units_setting PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
    add_test(NAME prism_hydra_media_units_setting_env COMMAND prism_hydra_scene_bridge_test media-units-setting)
    set_tests_properties(prism_hydra_media_units_setting_env PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_MEDIA_UNITS=auto")
    # prism:denoise:memoryBudgetMiB: the variable > the built-in default, settings over it (the variable unset and set).
    add_test(NAME prism_hydra_denoise_memory_setting COMMAND prism_hydra_scene_bridge_test denoise-memory-setting)
    set_tests_properties(prism_hydra_denoise_memory_setting PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
    add_test(NAME prism_hydra_denoise_memory_setting_env COMMAND prism_hydra_scene_bridge_test denoise-memory-setting)
    set_tests_properties(prism_hydra_denoise_memory_setting_env PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DENOISE_MEMORY_BUDGET_MIB=2048")
    # prism:hydra:gpuPresentation: PRISM_HYDRA_GPU_PRESENTATION > on, settings over it (the variable unset and set).
    add_test(NAME prism_hydra_gpu_presentation_setting
        COMMAND prism_hydra_scene_bridge_test gpu-presentation-setting)
    set_tests_properties(prism_hydra_gpu_presentation_setting PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
    add_test(NAME prism_hydra_gpu_presentation_setting_env
        COMMAND prism_hydra_scene_bridge_test gpu-presentation-setting)
    set_tests_properties(prism_hydra_gpu_presentation_setting_env PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_HYDRA_GPU_PRESENTATION=0")
    # Every front end starts from the same defaults (include/prism/defaults.h):
    # the CLI's options, the delegate's settings and descriptors and the C++
    # API's structs, with the PRISM_* variables unset and set. No device opens.
    # The host render thread's priority: raise and restore rules. No device opens.
    add_test(NAME prism_hydra_host_thread_priority COMMAND prism_hydra_scene_bridge_test host-thread-priority)
    add_test(NAME prism_defaults_drift COMMAND prism_hydra_scene_bridge_test defaults-drift)
    set_tests_properties(prism_defaults_drift PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_PIXEL_FILTER=")
    add_test(NAME prism_defaults_drift_env COMMAND prism_hydra_scene_bridge_test defaults-drift)
    set_tests_properties(prism_defaults_drift_env PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DEVICE=cpu;PRISM_PIXEL_CENTERS=1;PRISM_PIXEL_FILTER=box;PRISM_SUBDIVISION_LEVEL=3;PRISM_SUBDIVISION_MAX_FACES=1000;PRISM_DISPLACEMENT_LEVEL=1;PRISM_GPU_TEXTURE_PRECISION=16;PRISM_GPU_TEXTURE_FILTER=reference;PRISM_GPU_TEXTURE_BUDGET_MIB=256;PRISM_DENOISE_MEMORY_BUDGET_MIB=2048;PRISM_SHARED_TANGENTS=on;PRISM_MDL_COMPILE_MODE=class;PRISM_MEDIA_UNITS=auto;PRISM_CAUSTIC_PASS=on;PRISM_CPU_WORKER_PRIORITY=below;PRISM_CPU_RESERVED_THREADS=3;PRISM_PREVIEW_HOLD_MS=250;PRISM_KEEP_PASS_SCRATCH=1;PRISM_HYDRA_HOST_THREAD_PRIORITY=normal")
    # prism:geometry:sharedTangents auto: edited scenes convert their meshes as a fresh load of the
    # edited scene does (vertex counts and images), on the CPU.
    add_test(NAME prism_hydra_shared_tangents_edits
        COMMAND prism_hydra_scene_bridge_test shared-tangents-edits)
    set_tests_properties(prism_hydra_shared_tangents_edits PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
    # Displacement by a geometry subset's material: an edited subset or mesh converts as a fresh load
    # of the edited scene does, on the CPU.
    add_test(NAME prism_hydra_subset_displacement_edits
        COMMAND prism_hydra_scene_bridge_test subset-displacement-edits)
    set_tests_properties(prism_hydra_subset_displacement_edits PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
    # prism:geometry:sharedTangents auto: a mesh evicted by the hidden-geometry budget comes back
    # converted as a fresh load of the scene converts it, on the CPU.
    add_test(NAME prism_hydra_shared_tangents_eviction
        COMMAND prism_hydra_scene_bridge_test shared-tangents-eviction)
    set_tests_properties(prism_hydra_shared_tangents_eviction PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
    # The material plan statistics of a Vulkan device (GetStats), and the zero counts on the CPU
    # (prism_hydra_progress_status).
    add_test(NAME prism_hydra_material_plan_stats_vulkan
        COMMAND prism_hydra_scene_bridge_test material-plan-stats)
    set_tests_properties(prism_hydra_material_plan_stats_vulkan PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # An image over the GPU's buffer limits (PRISM_GPU_MAX_BUFFER_BYTES) ends the render
    # with a reported error, without a crash or a hang, and the session renders on after
    # it, on Vulkan.
    add_test(NAME prism_hydra_gpu_buffer_limit_vulkan
        COMMAND prism_hydra_scene_bridge_test gpu-buffer-limit)
    set_tests_properties(prism_hydra_gpu_buffer_limit_vulkan PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77 TIMEOUT 600)
    # A converged render never holds an earlier render's pixels: a failed run
    # (PRISM_TEST_RENDER_FAILURE), an output of zero size and an empty scene
    # leave every AOV empty, and a new accumulation drops the previous
    # denoise, on the CPU.
    add_test(NAME prism_hydra_stale_buffers_cpu
        COMMAND prism_hydra_scene_bridge_test stale-buffers)
    set_tests_properties(prism_hydra_stale_buffers_cpu PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DEVICE=cpu")
    # The statistics a host reads to tell whether the displayed frame is of
    # the current scene and camera and whether the render failed
    # (renderError, prismError, displayedFrameCurrent), and
    # prism:preview:enabled, on the CPU.
    add_test(NAME prism_hydra_host_stats_cpu
        COMMAND prism_hydra_scene_bridge_test host-stats)
    set_tests_properties(prism_hydra_host_stats_cpu PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DEVICE=cpu")
    # Progressive display isolation, cancellation and the preview to render
    # hand-over, on the CPU.
    add_test(NAME prism_hydra_progressive_cpu
        COMMAND prism_hydra_scene_bridge_test progressive)
    set_tests_properties(prism_hydra_progressive_cpu PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DEVICE=cpu")
    # Dome camera visibility, fractional coverage and its denoise, and the
    # host's default dome, on the CPU.
    add_test(NAME prism_hydra_coverage_cpu
        COMMAND prism_hydra_scene_bridge_test coverage)
    set_tests_properties(prism_hydra_coverage_cpu PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DEVICE=cpu")
    # The previews of interactive hosts (prism:preview:mode): the sizes of both
    # modes, the hand-over (holdSamples, holdMs), and the default filtered one
    # (the same image for every seed, nothing left in the accumulation; on a
    # GPU against the CPU).
    add_test(NAME prism_hydra_preview_mode_cpu
        COMMAND prism_hydra_scene_bridge_test preview-mode cpu)
    set_tests_properties(prism_hydra_preview_mode_cpu PROPERTIES TIMEOUT 600
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DEVICE=cpu")
    if(PRISM_ENABLE_VULKAN)
        add_test(NAME prism_hydra_preview_mode_vulkan
            COMMAND prism_hydra_scene_bridge_test preview-mode vulkan)
        set_tests_properties(prism_hydra_preview_mode_vulkan PROPERTIES TIMEOUT 900
            ENVIRONMENT "${_prism_test_environment}" LABELS gpu RESOURCE_LOCK gpu)
        # The same with previews that the device cannot filter: the host does.
        add_test(NAME prism_hydra_preview_filter_fallback_vulkan
            COMMAND prism_hydra_scene_bridge_test preview-mode vulkan)
        set_tests_properties(prism_hydra_preview_filter_fallback_vulkan PROPERTIES TIMEOUT 900
            ENVIRONMENT "${_prism_test_environment};PRISM_GPU_SIMULATE_PREVIEW_FILTER_FAILURE=1"
            PASS_REGULAR_EXPRESSION "filtered on the host \\(simulated failure.*preview mode tests passed"
            LABELS gpu RESOURCE_LOCK gpu)
    endif()
    if(PRISM_ENABLE_METAL)
        add_test(NAME prism_hydra_preview_mode_metal
            COMMAND prism_hydra_scene_bridge_test preview-mode metal)
        set_tests_properties(prism_hydra_preview_mode_metal PROPERTIES TIMEOUT 900
            ENVIRONMENT "${_prism_test_environment}" LABELS gpu RESOURCE_LOCK gpu)
        add_test(NAME prism_hydra_preview_filter_fallback_metal
            COMMAND prism_hydra_scene_bridge_test preview-mode metal)
        set_tests_properties(prism_hydra_preview_filter_fallback_metal PROPERTIES TIMEOUT 900
            ENVIRONMENT "${_prism_test_environment};PRISM_GPU_SIMULATE_PREVIEW_FILTER_FAILURE=1"
            PASS_REGULAR_EXPRESSION "filtered on the host \\(simulated failure.*preview mode tests passed"
            LABELS gpu RESOURCE_LOCK gpu)
    endif()
    # Execute's wait for the preview of its camera: what a host reads after it,
    # its limit, and every way a preview can fail to come. Alone, as other
    # tests delay the previews that it measures.
    add_test(NAME prism_hydra_preview_wait_cpu
        COMMAND prism_hydra_scene_bridge_test preview-wait cpu)
    set_tests_properties(prism_hydra_preview_wait_cpu PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE SKIP_RETURN_CODE 77
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DEVICE=cpu")
    foreach(_wait_device IN ITEMS vulkan metal)
        string(TOUPPER "${_wait_device}" _wait_option)
        if(PRISM_ENABLE_${_wait_option})
            add_test(NAME prism_hydra_preview_wait_${_wait_device}
                COMMAND prism_hydra_scene_bridge_test preview-wait ${_wait_device})
            set_tests_properties(prism_hydra_preview_wait_${_wait_device} PROPERTIES TIMEOUT 600
                ENVIRONMENT "${_prism_test_environment}" LABELS gpu RESOURCE_LOCK gpu)
            add_test(NAME prism_hydra_preview_wait_lost_${_wait_device}
                COMMAND prism_hydra_scene_bridge_test preview-wait-lost ${_wait_device})
            set_tests_properties(prism_hydra_preview_wait_lost_${_wait_device} PROPERTIES TIMEOUT 600
                ENVIRONMENT "${_prism_test_environment};PRISM_GPU_STRICT=0;PRISM_GPU_SIMULATE_DEVICE_LOST=40"
                LABELS gpu RESOURCE_LOCK gpu)
        endif()
    endforeach()
    # What previews publish: the id outputs are magnified when read, any
    # output a host reads holds each preview, a repeated preview keeps its
    # pixels, and every output matches a render without a preview once
    # converged.
    add_test(NAME prism_hydra_preview_publication_cpu
        COMMAND prism_hydra_scene_bridge_test preview-publication)
    set_tests_properties(prism_hydra_preview_publication_cpu PROPERTIES TIMEOUT 300
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DEVICE=cpu")
    # Which edits preview: single and rapid material value edits, dome edits.
    add_test(NAME prism_hydra_edit_previews_cpu
        COMMAND prism_hydra_scene_bridge_test edit-previews)
    set_tests_properties(prism_hydra_edit_previews_cpu PROPERTIES TIMEOUT 300
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DEVICE=cpu")
    # The same edits on Metal, whose previews trace on the GPU once its
    # kernel is built and filter on the CPU (the filter has no Metal version).
    if(PRISM_ENABLE_METAL)
        add_test(NAME prism_hydra_edit_previews_metal
            COMMAND prism_hydra_scene_bridge_test edit-previews)
        set_tests_properties(prism_hydra_edit_previews_metal PROPERTIES TIMEOUT 300
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=metal" LABELS gpu RESOURCE_LOCK gpu)
    endif()
    # The edit racing the spare-bank job (both orderings) alone, on the CPU.
    add_test(NAME prism_hydra_spare_bank_edit
        COMMAND prism_hydra_scene_bridge_test spare-bank-edit cpu)
    set_tests_properties(prism_hydra_spare_bank_edit PROPERTIES
        ENVIRONMENT "${_prism_test_environment}")
    foreach(_device cpu vulkan)
        add_test(NAME prism_hydra_adaptive_publication_${_device}
            COMMAND prism_hydra_scene_bridge_test adaptive-publication ${_device})
        set_tests_properties(prism_hydra_adaptive_publication_${_device} PROPERTIES
            ENVIRONMENT "${_prism_test_environment}")
    endforeach()
endif()

add_executable(prism_hydra_render_buffer_test
    tests/hydra/render_buffer_test.cpp src/hydra/render_buffer.cpp
    src/hydra/index_rprims.cpp)
target_include_directories(prism_hydra_render_buffer_test PRIVATE ${PXR_INCLUDE_DIRS})
target_link_libraries(prism_hydra_render_buffer_test PRIVATE PrismRT::core hd ${PXR_LIBRARIES})
add_test(NAME prism_hydra_render_buffer_test COMMAND prism_hydra_render_buffer_test)
set_tests_properties(prism_hydra_render_buffer_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
