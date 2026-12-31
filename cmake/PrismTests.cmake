# Core and CLI tests: materials, textures, caches, devices, scenes, sessions,
# motion and the CLI's exit and strict-mode checks. Included from the
# top-level CMakeLists.txt with PRISM_BUILD_HYDRA.

add_executable(prism_material_generation_cache_test tests/unit/materials/material_generation_cache.cpp)
target_link_libraries(prism_material_generation_cache_test PRIVATE PrismRT::core)
add_test(NAME prism_material_generation_cache_test COMMAND prism_material_generation_cache_test)
set_tests_properties(prism_material_generation_cache_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
add_executable(prism_captured_material_graph_test tests/unit/materials/captured_material_graph.cpp)
target_include_directories(prism_captured_material_graph_test PRIVATE ${PXR_INCLUDE_DIRS})
target_link_libraries(prism_captured_material_graph_test PRIVATE
    PrismRT::core hd ${PXR_LIBRARIES})
add_test(NAME prism_captured_material_graph_test COMMAND prism_captured_material_graph_test)
# prism:geometry:sharedTangents auto: which networks are free of the tangent frame.
add_executable(prism_tangent_frame_test tests/unit/materials/tangent_frame_test.cpp)
target_include_directories(prism_tangent_frame_test PRIVATE ${PXR_INCLUDE_DIRS})
target_link_libraries(prism_tangent_frame_test PRIVATE PrismRT::core hd ${PXR_LIBRARIES})
add_test(NAME prism_tangent_frame_test COMMAND prism_tangent_frame_test)
set_tests_properties(prism_tangent_frame_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
set_tests_properties(prism_captured_material_graph_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment}")
add_executable(prism_generated_mdl_cache_test tests/unit/materials/generated_mdl_cache.cpp)
target_link_libraries(prism_generated_mdl_cache_test PRIVATE PrismRT::core)
add_test(NAME prism_generated_mdl_cache_test COMMAND prism_generated_mdl_cache_test)
set_tests_properties(prism_generated_mdl_cache_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
add_test(NAME prism_generated_mdl_fresh_process_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/materials/generated_mdl_fresh_process.py"
        $<TARGET_FILE:prism_material_generation_cache_test>)
set_tests_properties(prism_generated_mdl_fresh_process_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
# The generated-MDL cache key follows the albedo tables and functions the generator adds.
add_test(NAME prism_generated_mdl_albedo_key_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/materials/generated_mdl_albedo_key.py"
        $<TARGET_FILE:prism_material_generation_cache_test>)
# Its processes read entries of ended ones, which a trim for the free-space
# floor may remove: the floor is out of reach.
set_tests_properties(prism_generated_mdl_albedo_key_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_MIN_FREE_GB=0.001" SKIP_RETURN_CODE 77)
add_test(NAME prism_generated_mdl_concurrent_process_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/materials/generated_mdl_concurrent_process.py"
        $<TARGET_FILE:prism_generated_mdl_cache_test>)
set_tests_properties(prism_generated_mdl_concurrent_process_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment}")
# tools/run_ci_tests.py: the tier selection, the digest of the test list and the CI configuration check.
add_test(NAME prism_run_ci_tests_test
    COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/tools/run_ci_tests_test.py"
        "${CMAKE_CTEST_COMMAND}")
set_tests_properties(prism_run_ci_tests_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
# No two tests that may run at the same time write the same output or cache
# folder (tools/check_test_isolation.py), so a parallel run is safe.
add_test(NAME prism_test_isolation_test
    COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_test_isolation.py"
        --build-dir "${CMAKE_BINARY_DIR}" --config $<CONFIG> --ctest "${CMAKE_CTEST_COMMAND}")
set_tests_properties(prism_test_isolation_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
    PASS_REGULAR_EXPRESSION "test isolation: ok")
add_executable(prism_texture_cache_benchmark tools/bench/texture_cache_benchmark.cpp)
target_link_libraries(prism_texture_cache_benchmark PRIVATE PrismRT::core)
# Edit latency of a large instanced scene (public Scene API, CPU device).
add_executable(prism_inplace_edit_benchmark tools/bench/inplace_edit_benchmark.cpp)
target_link_libraries(prism_inplace_edit_benchmark PRIVATE prism)
add_executable(prism_texture_digest tests/unit/textures/texture_digest.cpp)
target_link_libraries(prism_texture_digest PRIVATE PrismRT::core)

# The file names of Metal's pipeline archives, without a device.
add_executable(prism_pipeline_archive_target_test tests/unit/devices/pipeline_archive_target.cpp)
target_link_libraries(prism_pipeline_archive_target_test PRIVATE PrismRT::core)
add_test(NAME prism_pipeline_archive_target_test COMMAND prism_pipeline_archive_target_test)

if(PRISM_ENABLE_METAL AND PRISM_METAL_SPIRV_CROSS)
    # The Metal kernel's sources, SPIR-V and MSL for a scene, without a GPU.
    add_executable(prism_metal_kernel_dump tools/diagnostics/metal_kernel_dump.cpp)
    target_link_libraries(prism_metal_kernel_dump PRIVATE PrismRT::core)
    # The SPIRV-Cross path's kernel compiles and its argument buffer matches the
    # host's entries (DXC and SPIRV-Cross only: the shader compile parts' label).
    add_executable(prism_metal_spirv_cross_layout_test tests/unit/devices/metal_spirv_cross_layout.cpp)
    target_link_libraries(prism_metal_spirv_cross_layout_test PRIVATE PrismRT::core)
    # The kernels of scenes with volumes include NanoVDB's header.
    set(_prism_msl_volume_cases)
    if(PRISM_ENABLE_OPENVDB)
        set(_prism_msl_volume_cases "volumes|assets/scenes/InOneWeekend.usda|volumes"
            "volumes_callables|tests/hydra/fixtures/texture_filtering.usda|volumes_callables")
    endif()
    foreach(_case ${_prism_msl_volume_cases}
                  "spheres|assets/scenes/InOneWeekend.usda|spheres" "textures|tests/hydra/fixtures/texture_filtering.usda|"
                  "callables|tests/hydra/fixtures/texture_filtering.usda|callables"
                  "callables_layering|tests/hydra/fixtures/specular_layering_combined.usda|callables"
                  "caustic_aim|tests/hydra/fixtures/caustic_slit.usda|aim"
                  "caustic_aim_callables|tests/hydra/fixtures/caustic_mixed_glass.usda|aim_callables"
                  "caustic_sun|tests/hydra/fixtures/caustic_sun_lamps.usda|aim_sun"
                  "caustic_sun_callables|tests/hydra/fixtures/caustic_sun_lamps.usda|aim_sun_callables"
                  "hair|tests/hydra/fixtures/curves_hair.usda|hair" "hair_callables|tests/hydra/fixtures/curves_hair.usda|callables")
        string(REPLACE "|" ";" _fields "${_case}")
        list(GET _fields 0 _name)
        list(GET _fields 1 _scene)
        list(GET _fields 2 _mode)
        add_test(NAME prism_gpu_shader_compile_metal_msl_${_name}
            COMMAND prism_metal_spirv_cross_layout_test "${CMAKE_CURRENT_SOURCE_DIR}/${_scene}" ${_mode})
        set_tests_properties(prism_gpu_shader_compile_metal_msl_${_name} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/shader_compile/metal_msl_${_name}"
            TIMEOUT 600)
    endforeach()
endif()
add_executable(prism_gpu_shader_compile_test tests/unit/devices/gpu_shader_compile.cpp)
target_link_libraries(prism_gpu_shader_compile_test PRIVATE PrismRT::core)
if(PRISM_ENABLE_VULKAN)
    target_compile_definitions(prism_gpu_shader_compile_test PRIVATE PRISM_HAS_VULKAN=1)
endif()
# The compiles are DXC bound, so each part is its own test with a time limit
# of its own and a cache directory of its own (nothing shared between parts
# that may run together). None opens a device: they run DXC only, so they
# are labelled gpu (CPU-only runs with -LE gpu skip the compiles; the GPU and
# full runs include them) but take no GPU resource lock (see PrismTestLabels).
# Part name, the sections it runs (see the test's header), the time limit
# (elapsed seconds, with room for a machine that runs other builds).
set(_prism_shader_compile_parts
    "logic|logic|60"
    "kernel|kernel|1200"
    "raygen_aov|raygen_aov|600"
    "features_0_4|features=0-4|1800"
    "features_5_9|features=5-9|1800"
    "features_10_14|features=10-14|1800"
    "compact|compact|600"
    "callables|callables|600"
    "callables_split|callables_split|600"
    "dxil|dxil|1200"
    "dxil_aov|dxil_aov|1200"
    "nesting|nesting|1800")
foreach(_part IN LISTS _prism_shader_compile_parts)
    string(REPLACE "|" ";" _fields "${_part}")
    list(GET _fields 0 _name)
    list(GET _fields 1 _sections)
    list(GET _fields 2 _limit)
    add_test(NAME prism_gpu_shader_compile_${_name} COMMAND prism_gpu_shader_compile_test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/parity.usda" ${_sections})
    set_tests_properties(prism_gpu_shader_compile_${_name} PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/shader_compile/${_name}"
        TIMEOUT ${_limit})
endforeach()

# The Metal material callables of a textured scene leave the reference texture
# filter out without its kernel feature (DXC only, as the parts above).
add_executable(prism_metal_callable_source_test tests/unit/devices/metal_callable_source.cpp)
target_link_libraries(prism_metal_callable_source_test PRIVATE PrismRT::core)
add_test(NAME prism_gpu_shader_compile_metal_callables COMMAND prism_metal_callable_source_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/texture_filtering.usda")
set_tests_properties(prism_gpu_shader_compile_metal_callables PROPERTIES
    ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/shader_compile/metal_callables"
    TIMEOUT 300)

# The media kernel features a scene gets (no device): scattering,
# absorbing and no media; guiding on with its code kept (the default, also
# with PRISM_GPU_OMIT_MEDIUM_GUIDING=1, which needs guiding off), off
# (PRISM_GPU_MEDIUM_GUIDING=0) with the code kept, and off with it omitted.
add_executable(prism_media_kernel_features_test tests/unit/devices/media_kernel_features.cpp)
target_link_libraries(prism_media_kernel_features_test PRIVATE PrismRT::core)
foreach(_case "default::" "omit_ignored::1" "off:0:" "omit:0:1")
    string(REPLACE ":" ";" _parts "${_case}")
    list(GET _parts 0 _name)
    list(GET _parts 1 _guiding)
    list(GET _parts 2 _omit)
    add_test(NAME prism_media_kernel_features_test_${_name} COMMAND prism_media_kernel_features_test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/sss_glossy_cube.usda"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/gltf/volume_sphere.gltf"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/parity.usda"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/gpu/fixtures/material_coverage_gallery.usda")
    set_tests_properties(prism_media_kernel_features_test_${_name} PROPERTIES ENVIRONMENT
        "${_prism_test_environment};PRISM_GPU_MEDIUM_GUIDING=${_guiding};PRISM_GPU_OMIT_MEDIUM_GUIDING=${_omit}")
endforeach()

# The matched-boundary kernel feature follows the materials' boundaries:
# compiled in for fog behind an IOR-1 boundary, left out for a refracting one.
add_executable(prism_matched_boundary_kernel_feature_test tests/unit/devices/matched_boundary_kernel_feature.cpp)
target_link_libraries(prism_matched_boundary_kernel_feature_test PRIVATE PrismRT::core)
foreach(_guiding 1 0)
    add_test(NAME prism_matched_boundary_kernel_feature_test_${_guiding}
        COMMAND prism_matched_boundary_kernel_feature_test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/matched_boundary_fog.usda"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/sss_glossy_cube.usda")
    set_tests_properties(prism_matched_boundary_kernel_feature_test_${_guiding} PROPERTIES ENVIRONMENT
        "${_prism_test_environment};PRISM_GPU_MEDIUM_GUIDING=${_guiding}")
endforeach()

# The callables a kernel falls back to keep the scene's kernel features:
# MNEE left out of the raygen shader without smooth glass, kept with it (no device).
add_executable(prism_callable_fallback_features_test tests/unit/devices/callable_fallback_features.cpp)
target_link_libraries(prism_callable_fallback_features_test PRIVATE PrismRT::core)
if(PRISM_ENABLE_VULKAN)
    target_compile_definitions(prism_callable_fallback_features_test PRIVATE PRISM_HAS_VULKAN=1)
endif()
add_test(NAME prism_callable_fallback_features_test COMMAND prism_callable_fallback_features_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/untagged_colors.usda"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/denoise.usda")
set_tests_properties(prism_callable_fallback_features_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

# The caustic pass's material records (smooth lobes, the IOR at a wavelength)
# are what the CPU device asks of the materials (no device).
add_executable(prism_caustic_material_records_test tests/unit/devices/caustic_material_records.cpp)
target_link_libraries(prism_caustic_material_records_test PRIVATE PrismRT::core)
add_test(NAME prism_caustic_material_records_test COMMAND prism_caustic_material_records_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/caustic_mixed_glass.usda")
set_tests_properties(prism_caustic_material_records_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

# The Vulkan material shaders of several textured emitters and a rough
# glass stay within the driver's compile budget (DXC only, no device).
if(PRISM_ENABLE_VULKAN)
    add_executable(prism_gpu_program_budget_test tests/unit/devices/gpu_program_budget.cpp)
    target_link_libraries(prism_gpu_program_budget_test PRIVATE PrismRT::core)
    add_test(NAME prism_gpu_program_budget_test COMMAND prism_gpu_program_budget_test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/textured_emitters_glass.usda")
    set_tests_properties(prism_gpu_program_budget_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
endif()

# The notes of the Vulkan raygen prediction: textured emitters note
# themselves while materials load (PRISM_VARYING_EMITTERS); others do
# not; the USD loader's scene outlook predicts the scene-level kernel
# features of the committed scene, and so do a glTF scene's commit and
# the noted render settings (culling, texture streaming); emitting
# materials beside a dome predict the dome's own light table.
add_executable(prism_gpu_scene_reuse_test tests/unit/devices/gpu_scene_reuse_test.cpp)
target_link_libraries(prism_gpu_scene_reuse_test PRIVATE PrismRT::core)
add_test(NAME prism_gpu_scene_reuse_test COMMAND prism_gpu_scene_reuse_test)
set_tests_properties(prism_gpu_scene_reuse_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
# A hair material on geometry other than curves: one warning per renderer from
# the CPU's and the GPU devices' scene preparation (no GPU device).
add_executable(prism_hair_surfaces_test tests/unit/devices/hair_surfaces_test.cpp)
target_link_libraries(prism_hair_surfaces_test PRIVATE PrismRT::core)
add_test(NAME prism_hair_surfaces_test COMMAND prism_hair_surfaces_test)
set_tests_properties(prism_hair_surfaces_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
# The generated GPU code tests an angle for NaN before the loops of libbsdf's
# hair code that a NaN may never leave (runs DXC, no device).
add_executable(prism_hair_program_loops_test tests/unit/devices/hair_program_loops.cpp)
target_link_libraries(prism_hair_program_loops_test PRIVATE PrismRT::core)
if(PRISM_ENABLE_VULKAN)
    target_compile_definitions(prism_hair_program_loops_test PRIVATE PRISM_HAS_VULKAN=1)
endif()
add_test(NAME prism_hair_program_loops_test COMMAND prism_hair_program_loops_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/curves_hair.usda")
set_tests_properties(prism_hair_program_loops_test PROPERTIES TIMEOUT 300
    ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/shader_compile/hair_loops")
# The filtered preview's filter on each GPU device against the host's,
# bit for bit (exit code 77: no such device).
if(PRISM_ENABLE_VULKAN OR PRISM_ENABLE_METAL)
    add_executable(prism_preview_filter_test tests/unit/devices/preview_filter_test.cpp)
    target_link_libraries(prism_preview_filter_test PRIVATE PrismRT::core)
endif()
foreach(_device IN ITEMS vulkan metal)
    string(TOUPPER ${_device} _switch)
    if(PRISM_ENABLE_${_switch})
        add_test(NAME prism_preview_filter_${_device}_test COMMAND prism_preview_filter_test ${_device})
        set_tests_properties(prism_preview_filter_${_device}_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/preview_filter_cache"
            SKIP_RETURN_CODE 77 LABELS gpu RESOURCE_LOCK gpu)
    endif()
endforeach()
# The Vulkan one without free device memory: its images stay in the host's.
if(PRISM_ENABLE_VULKAN)
    add_test(NAME prism_preview_filter_vulkan_host_memory_test COMMAND prism_preview_filter_test vulkan)
    set_tests_properties(prism_preview_filter_vulkan_host_memory_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/preview_filter_cache;PRISM_GPU_FREE_MEMORY_MIB=0;PRISM_GPU_VERBOSE=1"
        PASS_REGULAR_EXPRESSION "images in host memory.*matches the host filter bit for bit"
        SKIP_RETURN_CODE 77 LABELS gpu RESOURCE_LOCK gpu)
endif()
# A damaged file in the shader cache is compiled again.
if(PRISM_ENABLE_METAL)
    add_test(NAME prism_preview_filter_metal_damaged_cache_test
        COMMAND prism_preview_filter_test metal damaged-cache "${CMAKE_BINARY_DIR}/preview_filter_damaged_cache")
    set_tests_properties(prism_preview_filter_metal_damaged_cache_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}"
        SKIP_RETURN_CODE 77 LABELS gpu RESOURCE_LOCK gpu)
endif()
# The handles that name memory of the card for another graphics API.
add_executable(prism_shared_handle_test tests/unit/devices/shared_handle_test.cpp)
target_link_libraries(prism_shared_handle_test PRIVATE PrismRT::core)
add_test(NAME prism_shared_handle_test COMMAND prism_shared_handle_test)
set_tests_properties(prism_shared_handle_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
# Every core Vulkan function the device calls is in the table that builds
# opening the loader at run time resolve (src/device/vulkan/vulkan_functions.inc),
# checked on every platform: a missing one compiles only where the loader is
# linked (Windows).
if(Python3_EXECUTABLE)
    add_test(NAME prism_loader_function_table_test
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_vulkan_functions.py"
            "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
add_executable(prism_gpu_scene_material_tables_test tests/unit/devices/gpu_scene_material_tables_test.cpp)
target_link_libraries(prism_gpu_scene_material_tables_test PRIVATE PrismRT::core)
add_test(NAME prism_gpu_scene_material_tables_test COMMAND prism_gpu_scene_material_tables_test)
set_tests_properties(prism_gpu_scene_material_tables_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
add_executable(prism_shader_pack_test tests/unit/devices/shader_pack_test.cpp)
target_link_libraries(prism_shader_pack_test PRIVATE PrismRT::core)
if(PRISM_ENABLE_VULKAN)
    target_compile_definitions(prism_shader_pack_test PRIVATE PRISM_HAS_VULKAN=1)
endif()
set(_prism_shader_pack_built "")
if(TARGET prism_shader_pack)
    set(_prism_shader_pack_built "$<TARGET_FILE_DIR:prism>/prism_shaders.pack")
endif()
add_test(NAME prism_shader_pack_test COMMAND prism_shader_pack_test
    "${CMAKE_BINARY_DIR}/shader_pack_test" ${_prism_shader_pack_built})
set_tests_properties(prism_shader_pack_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
add_executable(prism_raygen_prewarm_test tests/unit/devices/raygen_prewarm.cpp)
target_link_libraries(prism_raygen_prewarm_test PRIVATE PrismRT::core)
add_test(NAME prism_raygen_prewarm_test COMMAND prism_raygen_prewarm_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/textured_emitter.usda"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/parity.usda"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/lights.usda"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/linking.usda"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/ies_light.usda"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/spotlight.usda"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/rect_light_texture.usda"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/light_lobes.usda"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/env_dome.usda"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/gltf/loader_light_spot.gltf"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/gltf/textured.gltf"
    --sampling "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/dispersion.usda"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/mnee_ball.usda"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/mnee_textured_bulb.usda"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/two_lights.usda"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/thin_walled_glass.usda"
    --dome-emitters "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/mis_rough_metal.usda")
set_tests_properties(prism_raygen_prewarm_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

add_executable(prism_gpu_codegen_dump tests/unit/devices/gpu_codegen_dump.cpp)
target_link_libraries(prism_gpu_codegen_dump PRIVATE PrismRT::core)
# The compute kernel's MDL code is the same in fresh processes (no device):
# native instances of distinct prototypes, which the stage numbers in a
# different order on each load, each with a program of its own.
add_test(NAME prism_program_kernel_fresh_process_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/devices/program_kernel_fresh_process.py"
        $<TARGET_FILE:prism_gpu_codegen_dump>
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/native_prototype_order.usda")
set_tests_properties(prism_program_kernel_fresh_process_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

add_executable(prism_device_selection_test tests/unit/devices/device_selection.cpp)
target_link_libraries(prism_device_selection_test PRIVATE PrismRT::core)
add_test(NAME prism_device_selection_test COMMAND prism_device_selection_test)
# Device selection reports the CPU fallback it tests: never strict.
set_tests_properties(prism_device_selection_test PROPERTIES ENVIRONMENT "PRISM_GPU_STRICT=0")
# GPU shader failures are reported (device/gpu/shader_failure.h), and strict
# mode ends the process on one. No device is opened: the GPU devices are
# disabled, which strict mode does not count as a fallback.
add_executable(prism_gpu_shader_failure_test tests/unit/devices/shader_failure_test.cpp)
target_link_libraries(prism_gpu_shader_failure_test PRIVATE PrismRT::core)
add_test(NAME prism_gpu_shader_failure_test COMMAND prism_gpu_shader_failure_test)
add_test(NAME prism_gpu_shader_failure_strict_report COMMAND prism_gpu_shader_failure_test strict-report)
set_tests_properties(prism_gpu_shader_failure_strict_report PROPERTIES
    PASS_REGULAR_EXPRESSION "PRISM_GPU_STRICT: ending the process \\(exit code 3\\)"
    FAIL_REGULAR_EXPRESSION "returned normally")
# The build's shader check catches an error in a static shader: the kernels
# name an undefined identifier (--inject-error) and the check fails with
# DXC's message. Runs DXC only and opens no device.
if(TARGET prism_shader_check)
    add_test(NAME prism_gpu_shader_compile_check_broken
        COMMAND ${CMAKE_COMMAND} "-DTOOL=$<TARGET_FILE:prism_shader_check>"
            "-DWORK=${CMAKE_BINARY_DIR}/shader_check_broken" "-DDLL_DIRS=${_prism_shader_check_path}"
            "-DDXC=${PRISM_DXC_EXECUTABLE}" "-DSHADERS=${CMAKE_CURRENT_SOURCE_DIR}/shaders"
            "-DEXTRA_ARGS=--inject-error|--only|-kernel-none" "-DEXPECT_ERROR=undeclared identifier 'kPrismTestUndefinedName'"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunShaderCheck.cmake")
    set_tests_properties(prism_gpu_shader_compile_check_broken PROPERTIES TIMEOUT 300)
endif()
# What prism.dll has the loader map before main (src/core/tbbmalloc_import.cpp,
# src/core/delay_load.h).
add_executable(prism_startup_imports_test tests/unit/sdk/startup_imports.cpp)
target_link_libraries(prism_startup_imports_test PRIVATE PrismRT::core)
add_test(NAME prism_startup_imports_test COMMAND prism_startup_imports_test)
set_tests_properties(prism_startup_imports_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

# The renderer's options come from the environment only through
# RendererOptions::FromEnvironment.
add_executable(prism_renderer_options_test tests/unit/sdk/renderer_options.cpp)
target_link_libraries(prism_renderer_options_test PRIVATE PrismRT::core)
add_test(NAME prism_renderer_options_test COMMAND prism_renderer_options_test)

# Windows' 260-character path limit: the start-up check's decision, and
# the manifest of the shipped executables (long paths, the UTF-8 code page).
add_executable(prism_install_paths_test tests/unit/sdk/install_paths.cpp)
target_link_libraries(prism_install_paths_test PRIVATE PrismRT::core)
add_test(NAME prism_install_paths_test COMMAND prism_install_paths_test)
if(MSVC AND Python3_EXECUTABLE)
    set(_prism_manifest_exes $<TARGET_FILE:PrismRT>)
    if(TARGET prism_hydra_render)
        list(APPEND _prism_manifest_exes $<TARGET_FILE:prism_hydra_render>)
    endif()
    add_test(NAME prism_long_path_manifest_test
        COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cache/check_manifest.py"
            ${_prism_manifest_exes})
endif()

add_executable(prism_opaque_occluders_test tests/unit/devices/opaque_occluders_test.cpp)
target_link_libraries(prism_opaque_occluders_test PRIVATE PrismRT::core)
add_test(NAME prism_opaque_occluders_test COMMAND prism_opaque_occluders_test)

add_executable(prism_progressive_preview_stop_test tests/unit/devices/preview_stop_test.cpp)
target_include_directories(prism_progressive_preview_stop_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(prism_progressive_preview_stop_test PRIVATE prism)
add_test(NAME prism_progressive_preview_stop_test COMMAND prism_progressive_preview_stop_test)
set_tests_properties(prism_progressive_preview_stop_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

add_executable(prism_ray_footprint_test tests/unit/camera/ray_footprint.cpp)
target_link_libraries(prism_ray_footprint_test PRIVATE PrismRT::core)
add_test(NAME prism_ray_footprint_test COMMAND prism_ray_footprint_test)

add_executable(prism_triangle_corners_test tests/unit/scene/triangle_corners.cpp)
target_link_libraries(prism_triangle_corners_test PRIVATE PrismRT::core)
add_test(NAME prism_triangle_corners_test COMMAND prism_triangle_corners_test)

add_executable(prism_float4_cross_test tests/unit/math/float4_cross_test.cpp)
target_link_libraries(prism_float4_cross_test PRIVATE PrismRT::core)
add_test(NAME prism_float4_cross_test COMMAND prism_float4_cross_test)

add_executable(prism_mdl_texture_runtime_test tests/unit/materials/mdl_texture_runtime.cpp)
target_link_libraries(prism_mdl_texture_runtime_test PRIVATE PrismRT::core)
add_test(NAME prism_mdl_texture_runtime_test COMMAND prism_mdl_texture_runtime_test)
set_tests_properties(prism_mdl_texture_runtime_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

add_executable(prism_mdl_texture_target_test tests/unit/materials/mdl_texture_target.cpp)
target_link_libraries(prism_mdl_texture_target_test PRIVATE PrismRT::core)
add_test(NAME prism_mdl_texture_target_test COMMAND prism_mdl_texture_target_test)
set_tests_properties(prism_mdl_texture_target_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
# The native texture runtime against the MDL SDK's builtin resource handler:
# wrap modes, crops, texel fetches and channel expansion.
add_executable(prism_texture_runtime_conformance_test tests/unit/materials/texture_runtime_conformance.cpp)
target_link_libraries(prism_texture_runtime_conformance_test PRIVATE PrismRT::core)
add_test(NAME prism_texture_runtime_conformance_test COMMAND prism_texture_runtime_conformance_test)
set_tests_properties(prism_texture_runtime_conformance_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)

# The argument layout the MDL class compile emits, per value kind, against the
# native argument block; MdlProgramCode as the typed material program.
add_executable(prism_mdl_argument_layout_test tests/unit/materials/mdl_argument_layout.cpp)
target_link_libraries(prism_mdl_argument_layout_test PRIVATE PrismRT::core)
add_test(NAME prism_mdl_argument_layout_test COMMAND prism_mdl_argument_layout_test)
set_tests_properties(prism_mdl_argument_layout_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
add_executable(prism_material_program_adapter_test tests/unit/materials/material_program_adapter.cpp)
target_link_libraries(prism_material_program_adapter_test PRIVATE PrismRT::core)
add_test(NAME prism_material_program_adapter_test COMMAND prism_material_program_adapter_test)

# MDL compiler messages: unused-code warnings are verbose only, each
# message prints once, published textures resolve without C295.
add_executable(prism_mdl_messages_test tests/unit/materials/mdl_messages.cpp)
target_link_libraries(prism_mdl_messages_test PRIVATE PrismRT::core)
add_test(NAME prism_mdl_messages_test COMMAND prism_mdl_messages_test)
set_tests_properties(prism_mdl_messages_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

add_executable(prism_texture_service_test tests/unit/textures/texture_service.cpp)
target_link_libraries(prism_texture_service_test PRIVATE PrismRT::core)
add_test(NAME prism_texture_service_test COMMAND prism_texture_service_test)

# A thread that waits in its own texture preparation takes no other one.
add_executable(prism_texture_tasks_test tests/unit/textures/texture_tasks.cpp)
target_link_libraries(prism_texture_tasks_test PRIVATE PrismRT::core OpenImageIO::OpenImageIO TBB::tbb)
foreach(_case IN ITEMS budget image copy)
    add_test(NAME prism_texture_tasks_${_case} COMMAND prism_texture_tasks_test ${_case})
    set_tests_properties(prism_texture_tasks_${_case} PROPERTIES TIMEOUT 60)
endforeach()

# The native texture sampler (PRISM_TEXTURE_SAMPLER=native) against
# OpenImageIO's texture system, lookup for lookup, and a pinned table of
# OpenImageIO's results.
add_executable(prism_native_sampler_test tests/unit/textures/native_sampler.cpp)
target_link_libraries(prism_native_sampler_test PRIVATE PrismRT::core OpenImageIO::OpenImageIO)
add_test(NAME prism_native_sampler_test COMMAND prism_native_sampler_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/textures/native_sampler_lookups.txt")
set_tests_properties(prism_native_sampler_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

# GPU texture copies: written on first GPU use, bit-identical from the
# .tx.exr or the decode, counted against the disk budget.
add_executable(prism_texture_gpu_copies_test tests/unit/textures/texture_gpu_copies.cpp)
target_link_libraries(prism_texture_gpu_copies_test PRIVATE PrismRT::core OpenImageIO::OpenImageIO)
add_test(NAME prism_texture_gpu_copies_test COMMAND prism_texture_gpu_copies_test)
set_tests_properties(prism_texture_gpu_copies_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

# The persistent caches as a whole (src/cache/cache.h, docs/caches.md): pins,
# the one LRU budget, clearing, the caches off.
add_executable(prism_cache_test tests/unit/cache/cache.cpp)
target_link_libraries(prism_cache_test PRIVATE PrismRT::core OpenImageIO::OpenImageIO)
add_test(NAME prism_cache_test COMMAND prism_cache_test)
set_tests_properties(prism_cache_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

# The platform's default cache locations and PRISM_CACHE_DIR over them.
add_executable(prism_cache_location_test tests/unit/cache/cache_location.cpp)
target_link_libraries(prism_cache_location_test PRIVATE PrismRT::core)
add_test(NAME prism_cache_location_test COMMAND prism_cache_location_test)
set_tests_properties(prism_cache_location_test PROPERTIES PASS_REGULAR_EXPRESSION "cache location: ok")

# The cache policy's pools, driver tags, volume-scaled defaults and
# setting names (src/cache/policy.h).
add_executable(prism_cache_policy_test tests/unit/cache/cache_policy.cpp)
target_link_libraries(prism_cache_policy_test PRIVATE PrismRT::core)
add_test(NAME prism_cache_policy_test COMMAND prism_cache_policy_test)
set_tests_properties(prism_cache_policy_test PROPERTIES PASS_REGULAR_EXPRESSION "cache policy: ok")

# Cache stores, their locks and session manifests (src/cache/store.h); the
# helper is the second process that holds a manifest (also used by the
# cache concurrency test).
add_executable(prism_cache_helper tests/unit/cache/cache_helper.cpp)
target_link_libraries(prism_cache_helper PRIVATE PrismRT::core)
add_executable(prism_cache_store_test tests/unit/cache/cache_store.cpp)
target_link_libraries(prism_cache_store_test PRIVATE PrismRT::core)
add_test(NAME prism_cache_store_test COMMAND prism_cache_store_test $<TARGET_FILE:prism_cache_helper>)
set_tests_properties(prism_cache_store_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment}" PASS_REGULAR_EXPRESSION "cache store: ok")

# The free-space floor and the per-session write cap (src/cache/disk_guard.h).
add_executable(prism_cache_disk_guard_test tests/unit/cache/cache_disk_guard.cpp)
target_link_libraries(prism_cache_disk_guard_test PRIVATE PrismRT::core)
add_test(NAME prism_cache_disk_guard_test COMMAND prism_cache_disk_guard_test)
set_tests_properties(prism_cache_disk_guard_test PROPERTIES PASS_REGULAR_EXPRESSION "cache disk guard: ok")
# They bound the time a write and a lock wait take: alone, so that other
# tests do not slow them.
set_tests_properties(prism_cache_store_test prism_cache_disk_guard_test PROPERTIES RUN_SERIAL TRUE)
# Below the floor, no trim removes the files of a shader compile that runs.
add_executable(prism_cache_compile_eviction_test tests/unit/cache/cache_compile_eviction.cpp)
target_link_libraries(prism_cache_compile_eviction_test PRIVATE PrismRT::core OpenImageIO::OpenImageIO)
add_test(NAME prism_cache_compile_eviction_test COMMAND prism_cache_compile_eviction_test)
set_tests_properties(prism_cache_compile_eviction_test PROPERTIES
    PASS_REGULAR_EXPRESSION "cache compile eviction: ok" FAIL_REGULAR_EXPRESSION "FAILED:")

# The policy's settings in every front end: the environment variables, the
# defaults, the names in the render settings table and in the documentation
# (src/cache/policy.h kPolicySettings), and clearing and reporting against
# manifests.
add_executable(prism_cache_settings_test tests/unit/cache/cache_settings.cpp)
target_link_libraries(prism_cache_settings_test PRIVATE PrismRT::core)
add_test(NAME prism_cache_settings_test COMMAND prism_cache_settings_test "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(prism_cache_settings_test PROPERTIES PASS_REGULAR_EXPRESSION "cache settings: ok")

# The code that decides cache keys and layouts changes only with the
# cache's format version (tests/unit/cache/cache_formats.manifest).
add_executable(prism_cache_format_test tests/unit/cache/cache_format.cpp)
target_compile_definitions(prism_cache_format_test PRIVATE
    PRISM_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME prism_cache_format_test COMMAND prism_cache_format_test)

# The trim engine (src/cache/trim_engine.h): order of removal, pools, locked
# files, the grace, the absence guard, the usage index, the triggers.
add_executable(prism_cache_trim_test tests/unit/cache/cache_trim.cpp)
target_link_libraries(prism_cache_trim_test PRIVATE PrismRT::core)
add_test(NAME prism_cache_trim_test COMMAND prism_cache_trim_test)
set_tests_properties(prism_cache_trim_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
    PASS_REGULAR_EXPRESSION "cache trim: ok")

# Trims against live helper processes (prism_cache_helper) that hold session
# manifests: their files stay and are not counted; writers at the free-space
# floor and a batch of start trims.
add_executable(prism_cache_concurrency_test tests/unit/cache/cache_concurrency.cpp)
target_link_libraries(prism_cache_concurrency_test PRIVATE PrismRT::core)
add_dependencies(prism_cache_concurrency_test prism_cache_helper)
add_test(NAME prism_cache_concurrency_test COMMAND prism_cache_concurrency_test)
set_tests_properties(prism_cache_concurrency_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
    PASS_REGULAR_EXPRESSION "cache concurrency: ok")

# The caches start on first use (src/cache/cache.h): a renderer, a scene, a
# session and the trim triggers touch no cache folder before it; concurrent
# first uses from threads and TBB tasks open one manifest.
add_executable(prism_cache_first_use_test tests/unit/cache/cache_first_use.cpp)
target_link_libraries(prism_cache_first_use_test PRIVATE PrismRT::core TBB::tbb)
add_test(NAME prism_cache_first_use_test COMMAND prism_cache_first_use_test)
set_tests_properties(prism_cache_first_use_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
    PASS_REGULAR_EXPRESSION "cache first use: ok")

# The render tests below share warm caches inside the build tree
# (build/test-cache and the per-test folders named in their
# environments); every test of ours that makes a cache of its own removes
# it (tests/unit/scoped_cache_dir.h). `cmake --build build --target
# prism_clean_test_caches` empties the shared ones.
add_custom_target(prism_clean_test_caches
    COMMAND ${CMAKE_COMMAND} -E remove_directory "${CMAKE_BINARY_DIR}/test-cache"
    COMMAND ${CMAKE_COMMAND} -E remove_directory "${CMAKE_BINARY_DIR}/hydra/teardown_cache_cpu"
    COMMAND ${CMAKE_COMMAND} -E remove_directory "${CMAKE_BINARY_DIR}/hydra/teardown_cache_vulkan"
    COMMAND ${CMAKE_COMMAND} -E remove_directory "${CMAKE_BINARY_DIR}/hydra/teardown_cache_compiling"
    COMMAND ${CMAKE_COMMAND} -E remove_directory "${CMAKE_BINARY_DIR}/hydra/teardown_cache_cold"
    COMMENT "Removing the shared test caches")

add_executable(prism_texture_streaming_test tests/unit/textures/texture_streaming.cpp)
target_link_libraries(prism_texture_streaming_test PRIVATE PrismRT::core)
add_test(NAME prism_texture_streaming_test COMMAND prism_texture_streaming_test)
add_executable(prism_gpu_buffer_limits_test tests/unit/devices/gpu_buffer_limits.cpp)
target_link_libraries(prism_gpu_buffer_limits_test PRIVATE PrismRT::core)
add_test(NAME prism_gpu_buffer_limits_test COMMAND prism_gpu_buffer_limits_test)

add_executable(prism_gpu_instance_split_test tests/unit/devices/gpu_instance_split.cpp)
target_link_libraries(prism_gpu_instance_split_test PRIVATE PrismRT::core)
add_test(NAME prism_gpu_instance_split_test COMMAND prism_gpu_instance_split_test)

add_executable(prism_gpu_dispatch_parts_test tests/unit/devices/gpu_dispatch_parts.cpp)
target_link_libraries(prism_gpu_dispatch_parts_test PRIVATE PrismRT::core)
add_test(NAME prism_gpu_dispatch_parts_test COMMAND prism_gpu_dispatch_parts_test)
# A scene with more lights than the GPU devices take; it renders on the CPU,
# which strict mode does not allow.
add_executable(prism_gpu_light_limit_test tests/unit/devices/gpu_light_limit.cpp)
target_link_libraries(prism_gpu_light_limit_test PRIVATE PrismRT::core)
foreach(_device vulkan metal)
    string(TOUPPER ${_device} _option)
    if(PRISM_ENABLE_${_option})
        add_test(NAME prism_gpu_light_limit_${_device} COMMAND prism_gpu_light_limit_test ${_device})
        set_tests_properties(prism_gpu_light_limit_${_device} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_GPU_STRICT=0" LABELS gpu RESOURCE_LOCK gpu)
    endif()
endforeach()

add_executable(prism_gpu_acceleration_budget_test tests/unit/devices/gpu_acceleration_budget.cpp)
target_link_libraries(prism_gpu_acceleration_budget_test PRIVATE PrismRT::core)
add_test(NAME prism_gpu_acceleration_budget_test COMMAND prism_gpu_acceleration_budget_test)

add_executable(prism_gpu_resource_limits_test tests/unit/devices/gpu_resource_limits.cpp)
target_link_libraries(prism_gpu_resource_limits_test PRIVATE PrismRT::core)
add_test(NAME prism_gpu_resource_limits_test COMMAND prism_gpu_resource_limits_test)

# The rules of the Vulkan kernels DXC does not check (runs DXC, no device).
if(PRISM_ENABLE_VULKAN)
    add_executable(prism_gpu_spirv_rules_test tests/unit/devices/spirv_rules.cpp)
    target_link_libraries(prism_gpu_spirv_rules_test PRIVATE PrismRT::core)
    add_test(NAME prism_gpu_spirv_rules_test COMMAND prism_gpu_spirv_rules_test)
endif()

# The heap and memory type the Vulkan device picks, on property tables (no device).
if(PRISM_ENABLE_VULKAN)
    add_executable(prism_gpu_memory_heaps_test tests/unit/devices/vulkan_memory_heaps.cpp)
    target_link_libraries(prism_gpu_memory_heaps_test PRIVATE PrismRT::core)
    add_test(NAME prism_gpu_memory_heaps_test COMMAND prism_gpu_memory_heaps_test)
endif()

add_executable(prism_gpu_vertex_attributes_test tests/unit/devices/gpu_vertex_attributes.cpp)
target_link_libraries(prism_gpu_vertex_attributes_test PRIVATE PrismRT::core)
add_test(NAME prism_gpu_vertex_attributes_test COMMAND prism_gpu_vertex_attributes_test)
set_tests_properties(prism_gpu_vertex_attributes_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

add_executable(prism_texture_writer_test tests/unit/textures/texture_writer.cpp)
target_link_libraries(prism_texture_writer_test PRIVATE PrismRT::core)
add_test(NAME prism_texture_writer_test COMMAND prism_texture_writer_test)
set_tests_properties(prism_texture_writer_test PROPERTIES TIMEOUT 300)
# DWA-compressed EXR round trips; runs only against OpenEXR older than 3.2
# (otherwise exits with the skip code).
add_executable(prism_exr_dwa_older_openexr_test tests/unit/textures/exr_dwa_older_openexr.cpp)
target_link_libraries(prism_exr_dwa_older_openexr_test PRIVATE OpenImageIO::OpenImageIO OpenEXR::OpenEXRCore)
add_test(NAME prism_exr_dwa_older_openexr_test COMMAND prism_exr_dwa_older_openexr_test)
set_tests_properties(prism_exr_dwa_older_openexr_test PROPERTIES SKIP_RETURN_CODE 77
    ENVIRONMENT "${_prism_test_environment}")
add_executable(prism_texture_mip_rounding_test tests/unit/textures/texture_mip_rounding.cpp)
target_link_libraries(prism_texture_mip_rounding_test PRIVATE PrismRT::core)
add_test(NAME prism_texture_mip_rounding_test COMMAND prism_texture_mip_rounding_test)
# Prepared 8-bit sRGB textures hold the correctly rounded EOTF of every code,
# so they are identical on every platform whatever its powf.
add_executable(prism_texture_srgb_decode_test tests/unit/textures/texture_srgb_decode.cpp)
target_link_libraries(prism_texture_srgb_decode_test PRIVATE PrismRT::core OpenImageIO::OpenImageIO)
add_test(NAME prism_texture_srgb_decode_test COMMAND prism_texture_srgb_decode_test)
set_tests_properties(prism_texture_srgb_decode_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

add_executable(prism_resolved_material_resource_test
    tests/unit/materials/resolved_material_resource.cpp)
target_include_directories(prism_resolved_material_resource_test PRIVATE ${PXR_INCLUDE_DIRS})
target_link_libraries(prism_resolved_material_resource_test PRIVATE
    PrismRT::core ${PXR_LIBRARIES})
add_test(NAME prism_resolved_material_resource_test
    COMMAND prism_resolved_material_resource_test)
# Its loop needs three threads, also where USD's thread limit is set lower.
set_tests_properties(prism_resolved_material_resource_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment};PXR_WORK_THREAD_LIMIT=0")
# Images decoded through OpenUSD's HioImage: OpenEXR files of one to four
# channels. The decoder writes into heap blocks sized from the image, so on
# Linux the test runs with glibc's malloc checker, which aborts on a write past
# the end of a block (not with a sanitizer, which brings its own allocator).
add_executable(prism_hio_image_decode_test tests/unit/materials/hio_image_decode.cpp)
target_include_directories(prism_hio_image_decode_test PRIVATE ${PXR_INCLUDE_DIRS})
target_link_libraries(prism_hio_image_decode_test PRIVATE
    PrismRT::core ${PXR_LIBRARIES} OpenImageIO::OpenImageIO)
add_test(NAME prism_hio_image_decode_test COMMAND prism_hio_image_decode_test)
set(_prism_hio_decode_environment ${_prism_test_environment})
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CXX_FLAGS MATCHES "-fsanitize")
    find_library(PRISM_MALLOC_DEBUG_LIBRARY NAMES libc_malloc_debug.so.0)
    if(PRISM_MALLOC_DEBUG_LIBRARY)
        list(APPEND _prism_hio_decode_environment
            "LD_PRELOAD=${PRISM_MALLOC_DEBUG_LIBRARY}" "MALLOC_CHECK_=3")
    endif()
endif()
set_tests_properties(prism_hio_image_decode_test PROPERTIES
    ENVIRONMENT "${_prism_hio_decode_environment}" SKIP_RETURN_CODE 77)
# Timestamp readers on many threads at once, each round in a fresh process.
add_test(NAME prism_resolved_material_resource_readers_stress
    COMMAND prism_resolved_material_resource_test --stress 25)
set_tests_properties(prism_resolved_material_resource_readers_stress PROPERTIES
    ENVIRONMENT "${_prism_test_environment}")

# The exit wait for background teardowns against the driver of a later device.
if(UNIX AND NOT APPLE)
    add_executable(prism_teardown_exit_order_test tests/unit/devices/teardown_exit_order.cpp)
    target_link_libraries(prism_teardown_exit_order_test PRIVATE PrismRT::core prism)
    add_test(NAME prism_teardown_exit_order_test COMMAND prism_teardown_exit_order_test)
    set_tests_properties(prism_teardown_exit_order_test PROPERTIES SKIP_RETURN_CODE 77)
endif()
# Background workers by key (device/keyed_workers.h), as the Vulkan device's
# light AOV variant compiles use them: a start for a listed key while another
# key's finished worker waits to be joined.
add_executable(prism_keyed_workers_test tests/unit/devices/keyed_workers_test.cpp)
target_link_libraries(prism_keyed_workers_test PRIVATE PrismRT::core)
add_test(NAME prism_keyed_workers_test COMMAND prism_keyed_workers_test)
# No transparent huge pages while a large BVH builds (src/scene/bvh_build_memory.h).
add_executable(prism_bvh_build_memory_test tests/unit/scene/bvh_build_memory_test.cpp)
target_link_libraries(prism_bvh_build_memory_test PRIVATE PrismRT::core)
add_test(NAME prism_bvh_build_memory_test COMMAND prism_bvh_build_memory_test)
# A Linux install names no build-machine directory absolutely (cmake/PrismRelocatableInstall.cmake).
if(UNIX AND NOT APPLE)
    find_program(PRISM_READELF readelf)
    if(PRISM_READELF)
        add_test(NAME prism_relocatable_install
            COMMAND ${CMAKE_COMMAND} "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DOUTPUT=${CMAKE_BINARY_DIR}/relocatable_install"
                "-DCONFIGURED_PREFIX=${CMAKE_INSTALL_PREFIX}" "-DBINDIR=${CMAKE_INSTALL_BINDIR}"
                "-DLIBDIR=${CMAKE_INSTALL_LIBDIR}" "-DREADELF=${PRISM_READELF}"
                -P "${CMAKE_SOURCE_DIR}/tests/unit/packaging/relocatable_install.cmake")
        set_tests_properties(prism_relocatable_install PROPERTIES TIMEOUT 600)
    endif()
endif()
# An installed PrismRT renders with only its installed prism_env.sh (macOS: the installed binaries
# carry no absolute rpaths; Linux: their $ORIGIN-relative RUNPATHs are computed for the prefix installed to;
# prism_env.sh puts prism-runtime.json's libraryDirs on the library path).
if(UNIX AND TARGET prism_compare_images)
    add_test(NAME prism_installed_env_render
        COMMAND /bin/bash "${CMAKE_SOURCE_DIR}/tests/unit/packaging/installed_env_render.sh"
            "${CMAKE_COMMAND}" "${CMAKE_BINARY_DIR}" "${CMAKE_BINARY_DIR}/installed_env_render"
            "$<TARGET_FILE:prism_compare_images>" "$<TARGET_FILE:PrismRT>"
            "${CMAKE_SOURCE_DIR}/assets/scenes/CornellBox.usda")
    set_tests_properties(prism_installed_env_render PROPERTIES ENVIRONMENT "${_prism_test_environment}"
        PASS_REGULAR_EXPRESSION "installed render: ok" TIMEOUT 600)
endif()
# prism_env.ps1 takes PRISM_BUILD_DIR in a checkout and ignores it in an install.
if(WIN32 AND Python3_EXECUTABLE)
    add_test(NAME prism_env_script_build_folder_test
        COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_SOURCE_DIR}/tests/unit/packaging/env_script_build_folder_test.py")
    set_tests_properties(prism_env_script_build_folder_test PROPERTIES PASS_REGULAR_EXPRESSION "env script build folder: ok")
endif()
# The package launchers pass docs/environment.md's variables on, but those that name a part of an
# installation.
if(Python3_EXECUTABLE)
    add_test(NAME prism_package_launcher_variables_test
        COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_SOURCE_DIR}/tests/unit/packaging/package_environment_test.py")
    set_tests_properties(prism_package_launcher_variables_test PROPERTIES PASS_REGULAR_EXPRESSION "package environment: ok")
endif()
if(UNIX)
    add_test(NAME prism_package_env_settings
        COMMAND /bin/bash "${CMAKE_SOURCE_DIR}/tests/unit/packaging/package_env_settings.sh" "${CMAKE_SOURCE_DIR}")
    set_tests_properties(prism_package_env_settings PROPERTIES PASS_REGULAR_EXPRESSION "package env settings: ok")
endif()
# The wheel and the macOS/Linux package scripts refuse a build that embeds its configured DXC path.
if(Python3_EXECUTABLE)
    add_test(NAME prism_embed_build_paths_guard
        COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_SOURCE_DIR}/tests/unit/packaging/embed_build_paths_guard.py")
    set_tests_properties(prism_embed_build_paths_guard PROPERTIES PASS_REGULAR_EXPRESSION "embed build paths guard: ok")
    # The package scripts' check for the staging and build folders matches whole path components.
    add_test(NAME prism_local_paths_guard
        COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_SOURCE_DIR}/tests/unit/packaging/local_paths_guard.py")
    set_tests_properties(prism_local_paths_guard PROPERTIES PASS_REGULAR_EXPRESSION "local paths guard: ok")
endif()
# The DXC the GPU devices run: PRISM_DXC, the configured one if it exists, else PATH.
add_executable(prism_dxc_executable_test tests/unit/devices/dxc_executable_test.cpp)
target_link_libraries(prism_dxc_executable_test PRIVATE PrismRT::core)
add_test(NAME prism_dxc_executable_test COMMAND prism_dxc_executable_test)
# DXC compiles in work directories of any name (runs DXC, no device).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND PRISM_ENABLE_VULKAN)
    add_executable(prism_dxc_folder_names_test tests/unit/devices/dxc_folder_names.cpp)
    target_link_libraries(prism_dxc_folder_names_test PRIVATE PrismRT::core)
    add_test(NAME prism_dxc_folder_names_test COMMAND prism_dxc_folder_names_test)
    set_tests_properties(prism_dxc_folder_names_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
endif()
# The phase functions' densities and samplers (shaders/integrator/phase.h).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/integrator/phase_functions.cpp")
    add_executable(prism_phase_functions_test tests/unit/integrator/phase_functions.cpp)
    target_link_libraries(prism_phase_functions_test PRIVATE PrismRT::core)
    add_test(NAME prism_phase_functions_test COMMAND prism_phase_functions_test)
endif()
# The channel choice and the roulette of random walks in media (shaders/integrator/media.h).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/integrator/medium_walks.cpp")
    add_executable(prism_medium_walks_test tests/unit/integrator/medium_walks.cpp)
    target_link_libraries(prism_medium_walks_test PRIVATE PrismRT::core)
    add_test(NAME prism_medium_walks_test COMMAND prism_medium_walks_test)
endif()
# The specular constraints of manifold next-event estimation (shaders/integrator/mnee.h).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/integrator/mnee_constraints.cpp")
    add_executable(prism_mnee_constraints_test tests/unit/integrator/mnee_constraints.cpp)
    target_link_libraries(prism_mnee_constraints_test PRIVATE PrismRT::core)
    add_test(NAME prism_mnee_constraints_test COMMAND prism_mnee_constraints_test)
endif()
# The caustic pass's smooth events, interiors and light emission (shaders/integrator/caustic.h).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/integrator/caustic.cpp")
    add_executable(prism_caustic_test tests/unit/integrator/caustic.cpp)
    target_link_libraries(prism_caustic_test PRIVATE PrismRT::core)
    add_test(NAME prism_caustic_test COMMAND prism_caustic_test)
endif()
# Its light paths from distant lights.
add_executable(prism_caustic_sun_test tests/unit/integrator/caustic_sun.cpp)
target_link_libraries(prism_caustic_sun_test PRIVATE PrismRT::core)
add_test(NAME prism_caustic_sun_test COMMAND prism_caustic_sun_test)
# The channel bands of the wavelengths dispersive glass refracts with (shaders/integrator/dispersion.h).
add_executable(prism_dispersion_bands_test tests/unit/integrator/dispersion.cpp)
target_link_libraries(prism_dispersion_bands_test PRIVATE PrismRT::core)
add_test(NAME prism_dispersion_bands_test COMMAND prism_dispersion_bands_test)
# The spheres its light paths are aimed at (src/device/caustic_scene.h).
add_executable(prism_caustic_targets_test tests/unit/devices/caustic_targets_test.cpp)
target_link_libraries(prism_caustic_targets_test PRIVATE PrismRT::core)
add_test(NAME prism_caustic_targets_test COMMAND prism_caustic_targets_test)
# The same list in the GPU devices' scene data, with its kernel feature (no device).
add_executable(prism_caustic_aim_scene_test tests/unit/devices/caustic_aim_scene.cpp)
target_link_libraries(prism_caustic_aim_scene_test PRIVATE PrismRT::core)
add_test(NAME prism_caustic_aim_scene_test COMMAND prism_caustic_aim_scene_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/caustic_slit.usda"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/caustic_mirrored_emitter.usda"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/caustic_mirror.usda")
set_tests_properties(prism_caustic_aim_scene_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
# What the caustic pass's light paths share with the path tracer, as HLSL, read back and compared
# with the C++ values: the density of aimed ones, and the lines from distant lights. DXC to SPIR-V
# with the Vulkan device's options (unoptimized) and with the Metal SPIRV-Cross path's (-O3).
if(PRISM_DXC_EXECUTABLE)
    file(GLOB _prism_caustic_headers CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/integrator/*.h")
    # The SPIR-V of a test kernel, compiled at the level OPT.
    function(prism_add_caustic_kernel OUTPUT NAME OPT)
        set(_source "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/integrator/${NAME}.hlsl")
        add_custom_command(OUTPUT "${OUTPUT}"
            COMMAND "${PRISM_DXC_EXECUTABLE}" -T cs_6_6 -E main -HV 2021 -spirv -fspv-target-env=vulkan1.3
                -${OPT} ${ARGN} -I "${CMAKE_CURRENT_SOURCE_DIR}/shaders" -Fo "${OUTPUT}" "${_source}"
            DEPENDS "${_source}" ${_prism_caustic_headers}
            COMMENT "Compiling the test kernel ${NAME} (-${OPT} ${ARGN})" VERBATIM)
    endfunction()
endif()
if(PRISM_ENABLE_VULKAN AND PRISM_DXC_EXECUTABLE)
    # Under the validation layer with GPU-assisted validation where the Vulkan SDK has it.
    set(_prism_aim_vulkan_env)
    if(WIN32 AND DEFINED ENV{VULKAN_SDK} AND EXISTS "$ENV{VULKAN_SDK}/Bin/VkLayer_khronos_validation.json")
        set(_prism_aim_vulkan_env "PRISM_TEST_VALIDATION=1")
    endif()
    foreach(_kind aim sun)
        set(_prism_caustic_spirv)
        foreach(_opt O0 O3)
            set(_spv "${CMAKE_BINARY_DIR}/caustic_${_kind}_kernel_${_opt}.spv")
            prism_add_caustic_kernel("${_spv}" caustic_${_kind}_kernel ${_opt})
            list(APPEND _prism_caustic_spirv "${_spv}")
        endforeach()
        add_custom_target(prism_caustic_${_kind}_kernels ALL DEPENDS ${_prism_caustic_spirv})
        add_executable(prism_caustic_${_kind}_vulkan_test tests/unit/integrator/caustic_${_kind}_vulkan.cpp)
        target_link_libraries(prism_caustic_${_kind}_vulkan_test PRIVATE PrismRT::core Vulkan::Vulkan)
        add_dependencies(prism_caustic_${_kind}_vulkan_test prism_caustic_${_kind}_kernels)
        add_test(NAME prism_caustic_${_kind}_vulkan_test COMMAND prism_caustic_${_kind}_vulkan_test ${_prism_caustic_spirv})
        set_tests_properties(prism_caustic_${_kind}_vulkan_test PROPERTIES ENVIRONMENT "${_prism_aim_vulkan_env}"
            SKIP_RETURN_CODE 77 LABELS gpu RESOURCE_LOCK gpu TIMEOUT 300)
    endforeach()
endif()
if(PRISM_ENABLE_METAL AND PRISM_METAL_SPIRV_CROSS AND PRISM_DXC_EXECUTABLE)
    set(_spv "${CMAKE_BINARY_DIR}/caustic_sun_kernel_metal.spv")
    prism_add_caustic_kernel("${_spv}" caustic_sun_kernel O3 -DPRISM_TEST_COUNT_BUFFER=1)
    add_custom_target(prism_caustic_sun_metal_kernel ALL DEPENDS "${_spv}")
    set_source_files_properties(tests/unit/integrator/caustic_sun_metal.mm PROPERTIES
        LANGUAGE CXX COMPILE_FLAGS "-x objective-c++ -fobjc-arc")
    add_executable(prism_caustic_sun_metal_test tests/unit/integrator/caustic_sun_metal.mm)
    target_link_libraries(prism_caustic_sun_metal_test PRIVATE PrismRT::core "-framework Metal" "-framework Foundation")
    add_dependencies(prism_caustic_sun_metal_test prism_caustic_sun_metal_kernel)
    add_test(NAME prism_caustic_sun_metal_test COMMAND prism_caustic_sun_metal_test "${_spv}")
    set_tests_properties(prism_caustic_sun_metal_test PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu RESOURCE_LOCK gpu TIMEOUT 300)
endif()
# The pixel filter: camera sample positions and the caustic pass's pixels (shaders/integrator/pixel_filter.h).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/integrator/pixel_filter.cpp")
    add_executable(prism_pixel_filter_test tests/unit/integrator/pixel_filter.cpp)
    target_link_libraries(prism_pixel_filter_test PRIVATE PrismRT::core)
    add_test(NAME prism_pixel_filter_test COMMAND prism_pixel_filter_test)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/lights/environment_sampling.cpp")
    add_executable(prism_environment_sampling_test tests/unit/lights/environment_sampling.cpp)
    target_link_libraries(prism_environment_sampling_test PRIVATE PrismRT::core)
    add_test(NAME prism_environment_sampling_test COMMAND prism_environment_sampling_test)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/mesh/subdivision.cpp")
    add_executable(prism_subdivision_test tests/unit/mesh/subdivision.cpp)
    target_link_libraries(prism_subdivision_test PRIVATE PrismRT::core)
    add_test(NAME prism_subdivision_test COMMAND prism_subdivision_test)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/lights/lights.cpp")
    add_executable(prism_lights_test tests/unit/lights/lights.cpp)
    target_link_libraries(prism_lights_test PRIVATE PrismRT::core)
    add_test(NAME prism_lights_test COMMAND prism_lights_test)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/lights/light_shaping.cpp")
    # UsdLuxShapingAPI and IES profiles (unit checks; the rendered checks
    # are with the parity fixtures below).
    add_executable(prism_light_shaping_test tests/unit/lights/light_shaping.cpp)
    target_link_libraries(prism_light_shaping_test PRIVATE PrismRT::core OpenImageIO::OpenImageIO)
    add_test(NAME prism_light_shaping_test COMMAND prism_light_shaping_test unit
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/ies/cosine_lobe.ies")
    set_tests_properties(prism_light_shaping_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/scene/scene_features.cpp")
    add_executable(prism_scene_features_test tests/unit/scene/scene_features.cpp)
    target_link_libraries(prism_scene_features_test PRIVATE OpenImageIO::OpenImageIO)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/color/color_management.cpp")
    add_executable(prism_color_management_test tests/unit/color/color_management.cpp)
    target_link_libraries(prism_color_management_test PRIVATE PrismRT::core)
    add_test(NAME prism_color_management_test COMMAND prism_color_management_test)
    set_tests_properties(prism_color_management_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}")
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/camera/camera_rays.cpp")
    add_executable(prism_camera_rays_test tests/unit/camera/camera_rays.cpp)
    target_link_libraries(prism_camera_rays_test PRIVATE PrismRT::core)
    add_test(NAME prism_camera_rays_test COMMAND prism_camera_rays_test)
endif()
# The core's std-only matrix math matches Gf bit for bit.
add_executable(prism_matrix4d_test tests/unit/sdk/matrix4d_test.cpp)
if(APPLE)
    # Gf's inline code compiled here must round as in OpenUSD's libraries,
    # which build without fused multiply-adds on Apple.
    target_compile_options(prism_matrix4d_test PRIVATE -ffp-contract=off)
endif()
target_link_libraries(prism_matrix4d_test PRIVATE PrismRT::core ${PXR_LIBRARIES})
add_test(NAME prism_matrix4d_test COMMAND prism_matrix4d_test)
# The std-only mesh source converts as its Vt adapter does.
add_executable(prism_mesh_source_test tests/unit/loaders/mesh_source_test.cpp)
target_link_libraries(prism_mesh_source_test PRIVATE PrismRT::core ${PXR_LIBRARIES})
add_test(NAME prism_mesh_source_test COMMAND prism_mesh_source_test)
# The texture coordinate set each loader tags a mesh's named primvars with.
add_executable(prism_texcoord_sets_test tests/unit/loaders/texcoord_sets_test.cpp)
target_link_libraries(prism_texcoord_sets_test PRIVATE PrismRT::core ${PXR_LIBRARIES})
add_test(NAME prism_texcoord_sets_test COMMAND prism_texcoord_sets_test)
# The texture coordinate sets a program reads and the kernel feature bounding
# the sets the GPU state fills.
add_executable(prism_texture_spaces_test tests/unit/devices/texture_spaces_test.cpp)
target_link_libraries(prism_texture_spaces_test PRIVATE PrismRT::core)
add_test(NAME prism_texture_spaces_test COMMAND prism_texture_spaces_test)
# prism:geometry:sharedTangents: merged vertex counts, mirrored UV seams, authored
# normals, degenerate UVs and re-evaluation.
add_executable(prism_shared_tangents_test tests/unit/mesh/shared_tangents_test.cpp)
target_link_libraries(prism_shared_tangents_test PRIVATE PrismRT::core)
add_test(NAME prism_shared_tangents_test COMMAND prism_shared_tangents_test)
# Merging the corners of a converted mesh gives what the hash-map merge gave.
add_executable(prism_vertex_merge_test tests/unit/mesh/vertex_merge_test.cpp)
target_link_libraries(prism_vertex_merge_test PRIVATE PrismRT::core)
add_test(NAME prism_vertex_merge_test COMMAND prism_vertex_merge_test)
# The polygon conversion cuts concave faces inside their outline and fans convex ones.
add_executable(prism_polygon_triangulation_test tests/unit/mesh/polygon_triangulation_test.cpp)
target_link_libraries(prism_polygon_triangulation_test PRIVATE PrismRT::core)
add_test(NAME prism_polygon_triangulation_test COMMAND prism_polygon_triangulation_test)
# A motion step's mesh keeps the vertices of the frame's where faces collapse or turn concave at the step.
add_executable(prism_motion_step_cuts_test tests/unit/mesh/motion_step_cuts_test.cpp)
target_link_libraries(prism_motion_step_cuts_test PRIVATE PrismRT::core)
add_test(NAME prism_motion_step_cuts_test COMMAND prism_motion_step_cuts_test)
# A displaced mesh prepared before its material is known and then displaced is the one-step conversion.
add_executable(prism_prepare_displace_test tests/unit/mesh/prepare_displace_test.cpp)
target_link_libraries(prism_prepare_displace_test PRIVATE PrismRT::core)
add_test(NAME prism_prepare_displace_test COMMAND prism_prepare_displace_test)
# Materials that displace some faces of a mesh: the others stay as they are, the borders closed.
add_executable(prism_displaced_subsets_test tests/unit/mesh/displaced_subsets_test.cpp)
target_link_libraries(prism_displaced_subsets_test PRIVATE PrismRT::core)
add_test(NAME prism_displaced_subsets_test COMMAND prism_displaced_subsets_test)
# The public scene API: scenes from arrays, commit, a CPU render, handles
# and errors. It links the core alone (no USD, glTF or OBJ module).
# One copy of the core per process: the CLI, hdPrism and prism_usd import
# prism.dll, only it holds the MDL runtime's code, and a process that
# links the core and loads hdPrism.dll has one prism.dll and one module
# exporting the MDL runtime accessor (tests/unit/sdk/single_runtime_test.cpp).
add_executable(prism_single_runtime_test tests/unit/sdk/single_runtime_test.cpp)
target_link_libraries(prism_single_runtime_test PRIVATE prism prism_usd)
add_dependencies(prism_single_runtime_test PrismRT hdPrism)
add_test(NAME prism_single_runtime_test COMMAND prism_single_runtime_test
    $<TARGET_FILE:prism> $<TARGET_FILE:prism_usd> $<TARGET_FILE:PrismRT> $<TARGET_FILE:hdPrism>)
set_tests_properties(prism_single_runtime_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)

add_executable(prism_scene_api_test tests/unit/scene/scene_api_test.cpp)
target_link_libraries(prism_scene_api_test PRIVATE prism)
add_test(NAME prism_scene_api_test COMMAND prism_scene_api_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/gltf/studio_env.hdr")
set_tests_properties(prism_scene_api_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
# The studio backdrop (prism/backdrop.h): scene bounds, the lights it
# renders at commit, removal, misuse, and the framing camera's border rays
# for aspect ratios 0.5 to 2.4. The core only.
add_executable(prism_backdrop_test tests/unit/scene/backdrop_test.cpp)
target_link_libraries(prism_backdrop_test PRIVATE prism)
add_test(NAME prism_backdrop_test COMMAND prism_backdrop_test)
set_tests_properties(prism_backdrop_test PROPERTIES ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
# Shadow catchers (InstanceDesc::shadowCatcher): shadows of a distant light
# and a dome against exact values, cutouts, links, every kind of object, the
# backdrop. The core only.
add_executable(prism_shadow_catcher_test tests/unit/scene/shadow_catcher_test.cpp)
target_link_libraries(prism_shadow_catcher_test PRIVATE prism)
add_test(NAME prism_shadow_catcher_test COMMAND prism_shadow_catcher_test)
set_tests_properties(prism_shadow_catcher_test PROPERTIES ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
foreach(_device vulkan metal)
    string(TOUPPER ${_device} _backend)
    if(PRISM_ENABLE_${_backend})
        add_test(NAME prism_shadow_catcher_kinds_${_device}_test COMMAND prism_shadow_catcher_test --device ${_device})
        set_tests_properties(prism_shadow_catcher_kinds_${_device}_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77 LABELS gpu RESOURCE_LOCK gpu)
    endif()
endforeach()
# The transparent background: glass and its colour against exact values,
# catchers, lights and objects behind it, and over white against the ordinary
# render. The core only.
add_executable(prism_transparent_background_test tests/unit/scene/transparent_background_test.cpp)
target_link_libraries(prism_transparent_background_test PRIVATE prism)
add_test(NAME prism_transparent_background_test COMMAND prism_transparent_background_test)
set_tests_properties(prism_transparent_background_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
foreach(_device vulkan metal)
    string(TOUPPER ${_device} _backend)
    if(PRISM_ENABLE_${_backend})
        add_test(NAME prism_transparent_background_${_device}_test
            COMMAND prism_transparent_background_test --device ${_device})
        # Its scenes compile several kernels.
        set_tests_properties(prism_transparent_background_${_device}_test PROPERTIES TIMEOUT 1200
            ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77 LABELS gpu RESOURCE_LOCK gpu)
    endif()
endforeach()
# BasisCurves: USD's counts per basis and wrap, the converted curves, widths,
# primvars, invalid curves, PrototypeId's layout and rays against placed
# curves. The core only.
add_executable(prism_curves_test tests/unit/scene/curves_test.cpp)
target_link_libraries(prism_curves_test PRIVATE prism)
add_test(NAME prism_curves_test COMMAND prism_curves_test)
set_tests_properties(prism_curves_test PROPERTIES ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
# The GPU devices' round-cone intersector against Embree's round linear
# curves on random curves and rays. The core only.
add_executable(prism_round_cone_test tests/unit/scene/round_cone_test.cpp)
target_link_libraries(prism_round_cone_test PRIVATE prism)
add_test(NAME prism_round_cone_test COMMAND prism_round_cone_test)
set_tests_properties(prism_round_cone_test PROPERTIES ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
# Curves traced as cubic segments: the shared intersector and its Embree
# geometry against a double-precision reference. The core only.
add_executable(prism_round_cubic_test tests/unit/scene/round_cubic_test.cpp)
target_link_libraries(prism_round_cubic_test PRIVATE prism)
add_test(NAME prism_round_cubic_test COMMAND prism_round_cubic_test)
set_tests_properties(prism_round_cubic_test PROPERTIES ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1")
# The public session API and prism_io: a CPU render into a RenderResult,
# AOVs, exposure, crops, cancellation, files, misuse. The core and
# prism_io only (no USD).
add_executable(prism_session_test tests/unit/session/session_test.cpp)
target_link_libraries(prism_session_test PRIVATE prism prism_io)
add_test(NAME prism_session_test COMMAND prism_session_test "${CMAKE_BINARY_DIR}/session_test")
set_tests_properties(prism_session_test PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
# Renderer::prepareDevice: taken once, by the session of the same device.
add_executable(prism_prepared_device_test tests/unit/session/prepared_device_test.cpp)
target_link_libraries(prism_prepared_device_test PRIVATE PrismRT::core)
add_test(NAME prism_prepared_device_test COMMAND prism_prepared_device_test)
set_tests_properties(prism_prepared_device_test PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
# The clipping range repair and the strict default, through the public headers.
add_executable(prism_session_camera_errors_test tests/unit/session/session_camera_errors_test.cpp)
target_link_libraries(prism_session_camera_errors_test PRIVATE prism)
add_test(NAME prism_session_camera_errors_test COMMAND prism_session_camera_errors_test)
set_tests_properties(prism_session_camera_errors_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1" TIMEOUT 300)
# Shared Embree buffers keep the tail padding Embree's 16-byte loads need.
add_executable(prism_embree_padding_test tests/unit/scene/embree_padding_test.cpp)
target_link_libraries(prism_embree_padding_test PRIVATE PrismRT::core)
add_test(NAME prism_embree_padding_test COMMAND prism_embree_padding_test)
# Motion blur (docs/motion_blur.md): the time helpers (resampling,
# stratification, velocities), and CPU renders against analytic results
# (blur width and energy, covered shutter fraction, camera against world
# motion, velocities against point samples, closed shutters bit-identical).
add_executable(prism_motion_test tests/unit/motion/motion_test.cpp)
target_link_libraries(prism_motion_test PRIVATE PrismRT::core)
add_test(NAME prism_motion_test COMMAND prism_motion_test)
add_executable(prism_motion_render_test tests/unit/motion/motion_render_test.cpp)
target_link_libraries(prism_motion_render_test PRIVATE prism prism_io)
add_test(NAME prism_motion_render_test COMMAND prism_motion_render_test "${CMAKE_BINARY_DIR}/motion_render_test")
set_tests_properties(prism_motion_render_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1" TIMEOUT 600)
# The progressive session: polling, pause/resume, cancel, restart, pick,
# sessions and commits sharing a scene. The core only.
add_executable(prism_session_progressive_test tests/unit/session/session_progressive_test.cpp)
target_link_libraries(prism_session_progressive_test PRIVATE prism)
add_test(NAME prism_session_progressive_test COMMAND prism_session_progressive_test)
set_tests_properties(prism_session_progressive_test PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 600)
# A failed GPU pass is no sample, on a device without a GPU.
add_executable(prism_failed_passes_test tests/unit/session/failed_passes_test.cpp)
target_link_libraries(prism_failed_passes_test PRIVATE PrismRT::core)
add_test(NAME prism_failed_passes_test COMMAND prism_failed_passes_test)
set_tests_properties(prism_failed_passes_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1" TIMEOUT 300)
add_executable(prism_adaptive_preview_test tests/unit/session/adaptive_preview_test.cpp)
target_include_directories(prism_adaptive_preview_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(prism_adaptive_preview_test PRIVATE prism)
add_test(NAME prism_adaptive_preview_test COMMAND prism_adaptive_preview_test)
# The placement tables revisions share (copy on write).
add_executable(prism_placement_table_test tests/unit/scene/placement_table_test.cpp)
target_include_directories(prism_placement_table_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(prism_placement_table_test PRIVATE prism)
add_test(NAME prism_placement_table_test COMMAND prism_placement_table_test)
# Incremental commits: what each dirty kind rebuilds, the spare revision
# updated in place, renders against full rebuilds, commits beside
# progressive renders. The core only.
add_executable(prism_scene_incremental_test tests/unit/scene/scene_incremental_test.cpp)
target_link_libraries(prism_scene_incremental_test PRIVATE prism)
add_test(NAME prism_scene_incremental_test COMMAND prism_scene_incremental_test)
set_tests_properties(prism_scene_incremental_test PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 900)
# Instance moves and random edits on one Vulkan session's device against fresh scenes.
if(PRISM_ENABLE_VULKAN)
    add_test(NAME prism_scene_incremental_vulkan_test COMMAND prism_scene_incremental_test vulkan-moves)
    add_test(NAME prism_scene_random_edits_vulkan_test COMMAND prism_scene_incremental_test vulkan-random-edits)
    set_tests_properties(prism_scene_incremental_vulkan_test prism_scene_random_edits_vulkan_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/scene_incremental_vulkan_cache"
        TIMEOUT 900 LABELS gpu RESOURCE_LOCK gpu)
endif()
# The same on Metal.
if(PRISM_ENABLE_METAL)
    add_test(NAME prism_scene_incremental_metal_test COMMAND prism_scene_incremental_test metal-moves)
    add_test(NAME prism_scene_random_edits_metal_test COMMAND prism_scene_incremental_test metal-random-edits)
    set_tests_properties(prism_scene_incremental_metal_test prism_scene_random_edits_metal_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/scene_incremental_metal_cache"
        TIMEOUT 900 LABELS gpu RESOURCE_LOCK gpu)
endif()
# Camera rays from the public CameraDesc match Gf and CameraUtil bit for bit.
add_executable(prism_camera_projection_test tests/unit/camera/camera_projection_test.cpp)
target_link_libraries(prism_camera_projection_test PRIVATE PrismRT::core ${PXR_LIBRARIES})
add_test(NAME prism_camera_projection_test COMMAND prism_camera_projection_test)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/loaders/usd_spheres.cpp")
    add_executable(prism_usd_spheres_test tests/unit/loaders/usd_spheres.cpp)
    target_link_libraries(prism_usd_spheres_test PRIVATE PrismRT::core ${PXR_LIBRARIES})
    add_test(NAME prism_usd_spheres_test COMMAND prism_usd_spheres_test)
    add_executable(prism_standalone_material_reuse_test tests/unit/materials/standalone_material_reuse.cpp)
    target_link_libraries(prism_standalone_material_reuse_test PRIVATE
        PrismRT::core ${PXR_LIBRARIES})
    add_test(NAME prism_standalone_material_reuse_test
        COMMAND prism_standalone_material_reuse_test)
    set_tests_properties(prism_standalone_material_reuse_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    add_executable(prism_cli_startup_banner_test tests/unit/cli/startup_banner_test.cpp src/cli/startup_banner.cpp)
    target_link_libraries(prism_cli_startup_banner_test PRIVATE prism prism_io ${PXR_LIBRARIES})
    add_test(NAME prism_cli_startup_banner COMMAND prism_cli_startup_banner_test)
    set_tests_properties(prism_cli_startup_banner PROPERTIES ENVIRONMENT "${_prism_test_environment}")
    # finishLibraryTeardown(), called at the end of the CLI and of prism_hydra_render,
    # waits for OpenUSD's detached teardown tasks and stops OpenImageIO's thread pool.
    add_executable(prism_process_exit_test tests/unit/cli/process_exit_test.cpp)
    target_include_directories(prism_process_exit_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" ${PXR_INCLUDE_DIRS})
    target_link_libraries(prism_process_exit_test PRIVATE ${PXR_LIBRARIES} OpenImageIO::OpenImageIO)
    add_test(NAME prism_process_exit COMMAND prism_process_exit_test)
    set_tests_properties(prism_process_exit PROPERTIES ENVIRONMENT "${_prism_test_environment}")
    # --media-units and prism:materials:mediaUnits: flag > RenderSettings >
    # PRISM_MEDIA_UNITS > scene; --texture-streaming the same over
    # PRISM_GPU_TEXTURE_STREAMING (the variables unset and set).
    add_executable(prism_cli_media_units_settings_test
        tests/unit/cli/media_units_settings.cpp src/cli/cli_options.cpp src/cli/cache_commands.cpp src/cli/clear_cache.cpp)
    target_link_libraries(prism_cli_media_units_settings_test PRIVATE
        prism_gltf prism_obj prism prism_io prism_usd ${PXR_LIBRARIES})
    add_test(NAME prism_cli_media_units_settings COMMAND prism_cli_media_units_settings_test)
    set_tests_properties(prism_cli_media_units_settings PROPERTIES
        ENVIRONMENT "${_prism_test_environment}")
    add_test(NAME prism_cli_media_units_settings_env COMMAND prism_cli_media_units_settings_test)
    set_tests_properties(prism_cli_media_units_settings_env PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_MEDIA_UNITS=auto;PRISM_GPU_TEXTURE_STREAMING=0")
    # The self-test's report (its content, no personal data), and a CPU run of
    # the whole self-test.
    add_executable(prism_self_test_report_test tests/unit/core/self_test_report.cpp)
    target_link_libraries(prism_self_test_report_test PRIVATE PrismRT::core)
    add_test(NAME prism_self_test_report COMMAND prism_self_test_report_test)
    set_tests_properties(prism_self_test_report PROPERTIES ENVIRONMENT "${_prism_test_environment}")
    add_test(NAME prism_cli_self_test
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
            -DOUTPUT=${CMAKE_BINARY_DIR}/cli_self_test_$<CONFIG>.txt
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_self_test_output.cmake)
    set_tests_properties(prism_cli_self_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DISABLE_METAL=1" TIMEOUT 900)
    add_test(NAME prism_cli_self_test_keeps_files
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
            -DOUTPUT=${CMAKE_BINARY_DIR}/cli_self_test_keeps_$<CONFIG>.usda
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_self_test_keeps_files.cmake)
    set_tests_properties(prism_cli_self_test_keeps_files PROPERTIES ENVIRONMENT "${_prism_test_environment}")
    foreach(_mode IN ITEMS hang slow)
        set(_name prism_cli_self_test_watchdog_${_mode})
        add_test(NAME ${_name}
            COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> -DMODE=${_mode}
                -DOUTPUT=${CMAKE_BINARY_DIR}/${_name}_$<CONFIG>.txt
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_self_test_watchdog.cmake)
        set_tests_properties(${_name} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_DISABLE_METAL=1" TIMEOUT 600)
    endforeach()
    set(_prism_self_test_devices)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_self_test_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_self_test_devices metal)
    endif()
    foreach(_device IN LISTS _prism_self_test_devices)
        # Without a GPU denoiser, the CPU's is the expected one and none can fail.
        set(_gpu_denoiser OFF)
        if((_device STREQUAL "vulkan" AND PRISM_ENABLE_VK_OIDN) OR (_device STREQUAL "metal" AND PRISM_ENABLE_OIDN))
            set(_gpu_denoiser ON)
        endif()
        foreach(_mode IN ITEMS healthy timeout lost shader denoise denoise_lost preview)
            if(_mode MATCHES "^denoise" AND NOT _gpu_denoiser)
                continue()
            endif()
            if(_mode STREQUAL "timeout" AND NOT _device STREQUAL "vulkan")
                continue()  # the hook is the Vulkan device's
            endif()
            set(_name prism_cli_self_test_${_mode}_${_device})
            add_test(NAME ${_name}
                COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> -DDEVICE=${_device} -DMODE=${_mode}
                    -DGPU_DENOISER=${_gpu_denoiser}
                    -DOUTPUT=${CMAKE_BINARY_DIR}/${_name}_$<CONFIG>.txt
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_self_test_fault.cmake)
            set_tests_properties(${_name} PROPERTIES
                ENVIRONMENT "${_prism_test_environment};PRISM_GPU_STRICT=0"
                LABELS gpu RESOURCE_LOCK gpu TIMEOUT 900 SKIP_REGULAR_EXPRESSION "test not run")
        endforeach()
    endforeach()
    # Every PRISM_* name in the sources is classified (docs/environment.md).
    add_executable(prism_environment_classes_test tests/unit/core/environment_classes.cpp)
    target_include_directories(prism_environment_classes_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME prism_environment_classes COMMAND prism_environment_classes_test "${CMAKE_CURRENT_SOURCE_DIR}")
    # The CLI loader's USD binding caches resolve as the uncached API.
    add_executable(prism_usd_binding_cache_test tests/unit/loaders/usd_binding_cache.cpp)
    target_link_libraries(prism_usd_binding_cache_test PRIVATE PrismRT::core ${PXR_LIBRARIES})
    add_test(NAME prism_usd_binding_cache_test COMMAND prism_usd_binding_cache_test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/render_settings_binding.usda"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/native_instance_bindings.usda"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/overlapping_subsets.usda"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/parity.usda")
    set_tests_properties(prism_usd_binding_cache_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
    # The caustic pass's material probe: smooth reflection and refraction lobes.
    add_executable(prism_smooth_lobes_test tests/unit/materials/smooth_lobes.cpp)
    target_link_libraries(prism_smooth_lobes_test PRIVATE PrismRT::core)
    add_test(NAME prism_smooth_lobes_test COMMAND prism_smooth_lobes_test)
    set_tests_properties(prism_smooth_lobes_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # The caustic pass's two densities at a rough receiver: the sample's and the evaluated one.
    add_executable(prism_caustic_pdf_test tests/unit/materials/caustic_pdf.cpp)
    target_link_libraries(prism_caustic_pdf_test PRIVATE PrismRT::core)
    add_test(NAME prism_caustic_pdf_test COMMAND prism_caustic_pdf_test)
    set_tests_properties(prism_caustic_pdf_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    add_executable(prism_openpbr_transmission_test tests/unit/materials/openpbr_transmission.cpp)
    target_link_libraries(prism_openpbr_transmission_test PRIVATE PrismRT::core)
    add_test(NAME prism_openpbr_transmission_test COMMAND prism_openpbr_transmission_test)
    set_tests_properties(prism_openpbr_transmission_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # Media units: the openpbr-length-units repair, the generator's unit
    # conversion and the compiled media in scene and auto mode.
    add_executable(prism_media_units_test tests/unit/materials/media_units.cpp)
    target_link_libraries(prism_media_units_test PRIVATE PrismRT::core)
    add_test(NAME prism_media_units_test COMMAND prism_media_units_test)
    set_tests_properties(prism_media_units_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # Node names that are no MDL identifiers (the multi-output-node-names repair).
    add_executable(prism_node_names_test tests/unit/materials/node_names_test.cpp)
    target_link_libraries(prism_node_names_test PRIVATE PrismRT::core)
    add_test(NAME prism_node_names_test COMMAND prism_node_names_test)
    set_tests_properties(prism_node_names_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    add_executable(prism_dielectric_albedo_test tests/unit/materials/dielectric_albedo.cpp)
    target_link_libraries(prism_dielectric_albedo_test PRIVATE prism)
    add_test(NAME prism_dielectric_albedo_test COMMAND prism_dielectric_albedo_test)
    set_tests_properties(prism_dielectric_albedo_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # Coats of open_pbr_surface and standard_surface layered as OpenPBR
    # specifies (the coat-layering repair), and their white furnace.
    add_executable(prism_coat_albedo_test tests/unit/materials/coat_albedo.cpp)
    target_link_libraries(prism_coat_albedo_test PRIVATE prism)
    add_test(NAME prism_coat_albedo_test COMMAND prism_coat_albedo_test)
    set_tests_properties(prism_coat_albedo_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # Specular layers of open_pbr_surface and standard_surface layered over
    # their diffuse base as OpenPBR specifies (the specular-layering repair).
    add_executable(prism_specular_albedo_test tests/unit/materials/specular_albedo.cpp)
    target_link_libraries(prism_specular_albedo_test PRIVATE prism)
    add_test(NAME prism_specular_albedo_test COMMAND prism_specular_albedo_test)
    set_tests_properties(prism_specular_albedo_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # Writes the specular-layering repair's albedo table
    # (src/material/materialx/repairs/specular_albedo_table.h); a tool, not a test.
    add_executable(prism_specular_albedo_table tests/unit/materials/specular_albedo_table.cpp)
    target_link_libraries(prism_specular_albedo_table PRIVATE prism TBB::tbb)
    # OpenPBR's thin-walled subsurface sheet scatters subsurface_color, split by
    # the anisotropy (the thin-walled-subsurface-color repair).
    add_executable(prism_thin_walled_subsurface_test tests/unit/materials/thin_walled_subsurface.cpp)
    target_link_libraries(prism_thin_walled_subsurface_test PRIVATE prism)
    add_test(NAME prism_thin_walled_subsurface_test COMMAND prism_thin_walled_subsurface_test)
    set_tests_properties(prism_thin_walled_subsurface_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # The layer-split repair keeps every layered BSDF's value (only the
    # sampling densities change).
    add_executable(prism_layer_split_exactness_test tests/unit/materials/layer_split_exactness.cpp)
    target_link_libraries(prism_layer_split_exactness_test PRIVATE prism)
    add_test(NAME prism_layer_split_exactness_test COMMAND prism_layer_split_exactness_test)
    set_tests_properties(prism_layer_split_exactness_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # A material's BSDF sample, evaluate and pdf functions agree as multiple
    # importance sampling needs them to.
    add_executable(prism_bsdf_consistency_test tests/unit/materials/bsdf_consistency.cpp)
    target_link_libraries(prism_bsdf_consistency_test PRIVATE prism)
    add_test(NAME prism_bsdf_consistency_test COMMAND prism_bsdf_consistency_test)
    set_tests_properties(prism_bsdf_consistency_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # The same with the materials' normal leaning 40 degrees (a strong normal map).
    add_test(NAME prism_bsdf_consistency_mapped_normal_test COMMAND prism_bsdf_consistency_test -m 40)
    set_tests_properties(prism_bsdf_consistency_mapped_normal_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # Rough refraction's evaluated value and density against the closed form and the samples.
    add_executable(prism_rough_refraction_test tests/unit/materials/rough_refraction.cpp)
    target_link_libraries(prism_rough_refraction_test PRIVATE prism)
    add_test(NAME prism_rough_refraction_test COMMAND prism_rough_refraction_test)
    set_tests_properties(prism_rough_refraction_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # The hair BSDF on curve hits: its white furnace, sampled against evaluated weights.
    add_executable(prism_hair_bsdf_test tests/unit/materials/hair_bsdf.cpp)
    target_link_libraries(prism_hair_bsdf_test PRIVATE prism)
    add_test(NAME prism_hair_bsdf_test COMMAND prism_hair_bsdf_test)
    set_tests_properties(prism_hair_bsdf_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # Every call returns for directions along the fibre, and for NaN ones.
    foreach(_call IN ITEMS sample evaluate)
        add_test(NAME prism_hair_bsdf_along_fibre_${_call}_test COMMAND prism_hair_bsdf_test --along-fibre ${_call})
        set_tests_properties(prism_hair_bsdf_along_fibre_${_call}_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77 TIMEOUT 120)
    endforeach()
    # EON (energy-compensated Oren-Nayar) albedo per channel, and its white furnace.
    add_executable(prism_eon_albedo_test tests/unit/materials/eon_albedo.cpp)
    target_link_libraries(prism_eon_albedo_test PRIVATE prism)
    add_test(NAME prism_eon_albedo_test COMMAND prism_eon_albedo_test)
    set_tests_properties(prism_eon_albedo_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # Stale-repair probes: each asserts that the upstream behaviour a
    # MaterialX repair works around is still there, so a dependency update
    # that fixes it fails the probe instead of leaving an obsolete repair.
    set(_prism_repair_probes
        unique-graph-node-names multi-output-node-names one-output-color-transform empty-image-color-space layers-over-mixes
        geomprop-values remap-color4 splittb-axis hair-slot hair-cuticle-angle uniform-colors constant-address-defaults
        thin-walled gltf-pbr-unit-ior-specular gltf-pbr-volume gltf-pbr-thin-walled gltf-pbr-unit-ior transmission-fresnel
        usd-preview-transmission lama-dielectric lama-generalized-schlick black-bases oren-nayar-energy
        dispersion thin-walled-subsurface-color layer-split height-gradients rough-dielectric-reflection
        color-space-names matrix-primvar-readers declared-input-types connection-types
        standard-surface-conductor-clamp openpbr-length-units old-mdl-layers-over-mixes old-mdl-unit-ior-reflections
        coat-layering coat-darkening specular-layering volume-shader volume-vdf-multiply)
    add_executable(prism_repair_probe_test tests/unit/materials/repair_probes.cpp)
    target_link_libraries(prism_repair_probe_test PRIVATE prism)
    foreach(_prism_probe IN LISTS _prism_repair_probes)
        add_test(NAME prism_repair_probe_${_prism_probe} COMMAND prism_repair_probe_test ${_prism_probe}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures")
        set_tests_properties(prism_repair_probe_${_prism_probe} PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77 LABELS repair_probe)
    endforeach()
    add_test(NAME prism_repair_probe_coverage COMMAND prism_repair_probe_test --coverage ${_prism_repair_probes})
    set_tests_properties(prism_repair_probe_coverage PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" LABELS repair_probe)
    # The probes ran against the MaterialX libraries tools/deps.json pins.
    add_test(NAME prism_repair_probe_library_pin COMMAND prism_repair_probe_test --library-pin
        "${PRISM_DEP_MATERIALX_LIBRARY_DIGEST}")
    set_tests_properties(prism_repair_probe_library_pin PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77 LABELS repair_probe)
    # Volume phase functions the renderer cannot follow are reported at load.
    add_executable(prism_volume_phase_warnings_test tests/unit/materials/volume_phase_warnings.cpp)
    target_link_libraries(prism_volume_phase_warnings_test PRIVATE prism)
    add_test(NAME prism_volume_phase_warnings_test COMMAND prism_volume_phase_warnings_test)
    set_tests_properties(prism_volume_phase_warnings_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # Media of df::fog_vdf and mixed VDFs: the CPU's pictures, and a GPU's against them.
    add_executable(prism_phase_media_render_test tests/unit/materials/phase_media_render.cpp)
    target_link_libraries(prism_phase_media_render_test PRIVATE PrismRT::core prism)
    set(_prism_phase_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_phase_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_phase_devices metal)
    endif()
    foreach(_device IN LISTS _prism_phase_devices)
        add_test(NAME prism_phase_media_render_${_device} COMMAND prism_phase_media_render_test ${_device})
        set_tests_properties(prism_phase_media_render_${_device} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/phase_media/${_device}"
            SKIP_RETURN_CODE 77 TIMEOUT 900)
        if(NOT _device STREQUAL "cpu")
            set_tests_properties(prism_phase_media_render_${_device} PROPERTIES LABELS gpu RESOURCE_LOCK gpu)
        endif()
    endforeach()
    # Scattering media under a constant dome: white ones show the dome, coloured ones what
    # the grey media of their channels show.
    add_executable(prism_medium_furnace_render_test tests/unit/materials/medium_furnace_render.cpp)
    target_link_libraries(prism_medium_furnace_render_test PRIVATE PrismRT::core prism)
    foreach(_device IN LISTS _prism_phase_devices)
        add_test(NAME prism_medium_furnace_render_${_device} COMMAND prism_medium_furnace_render_test ${_device})
        set_tests_properties(prism_medium_furnace_render_${_device} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/medium_furnace/${_device}"
            SKIP_RETURN_CODE 77 TIMEOUT 900)
        if(NOT _device STREQUAL "cpu")
            set_tests_properties(prism_medium_furnace_render_${_device} PROPERTIES LABELS gpu RESOURCE_LOCK gpu)
        endif()
    endforeach()
    # Materials differing only in a texcoord index are separate classes.
    add_executable(prism_texcoord_index_class_test tests/unit/materials/texcoord_index_class_test.cpp)
    target_link_libraries(prism_texcoord_index_class_test PRIVATE prism)
    add_test(NAME prism_texcoord_index_class_test COMMAND prism_texcoord_index_class_test)
    set_tests_properties(prism_texcoord_index_class_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # Material outputs: an output-only document compiles through the
    # unchanged generator and compilers, and evaluates to its value.
    add_executable(prism_material_outputs_probe tests/unit/materials/material_outputs_probe.cpp)
    target_link_libraries(prism_material_outputs_probe PRIVATE prism)
    add_test(NAME prism_material_outputs_probe COMMAND prism_material_outputs_probe
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures")
    set_tests_properties(prism_material_outputs_probe PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # Material AOVs through the public API (values, misses, failures,
    # strict mode, introspection, EXR names, independence, pi guard).
    add_executable(prism_material_aovs_test tests/unit/materials/material_aovs_test.cpp)
    target_link_libraries(prism_material_aovs_test PRIVATE prism prism_io OpenImageIO::OpenImageIO)
    add_test(NAME prism_material_aovs_test COMMAND prism_material_aovs_test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures")
    set_tests_properties(prism_material_aovs_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # UV layouts (texture baking): the UV plane's exact texels, mesh layout
    # coverage, tie rule and overlaps, geometry at texels, rejected inputs.
    add_executable(prism_uv_layout_test tests/unit/mesh/uv_layout_test.cpp)
    target_link_libraries(prism_uv_layout_test PRIVATE prism)
    add_test(NAME prism_uv_layout_test COMMAND prism_uv_layout_test)
    set_tests_properties(prism_uv_layout_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # Material AOVs of loader-made materials (SceneOptions::materialOutputs):
    # USD materials through the material service, templates, failures,
    # progressive sessions; and the checks of the CLI test below.
    if(TARGET prism_usd)
        add_executable(prism_material_aovs_usd_test tests/unit/materials/material_aovs_usd_test.cpp)
        target_link_libraries(prism_material_aovs_usd_test PRIVATE prism prism_usd OpenImageIO::OpenImageIO)
        add_test(NAME prism_material_aovs_usd_test COMMAND prism_material_aovs_usd_test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures")
        set_tests_properties(prism_material_aovs_usd_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77 TIMEOUT 600)
        # A scene renders bit-identical after other scenes in one process: the
        # process-wide material caches must not change which program a later
        # scene's material compiles into. The combined stage's OpenPBR materials
        # share a template; the scenes before it compile its OpenPBR material
        # on its own (with the specular-layering repair, and without it).
        add_executable(prism_material_order_test tests/unit/materials/material_order_test.cpp)
        target_link_libraries(prism_material_order_test PRIVATE prism prism_usd)
        set(_prism_order_fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures")
        add_test(NAME prism_material_order_test
            COMMAND ${CMAKE_COMMAND} "-DTEST=$<TARGET_FILE:prism_material_order_test>"
                "-DOUT=${CMAKE_BINARY_DIR}/material_order"
                "-DSCENE=${_prism_order_fixtures}/specular_layering_combined.usda"
                "-DBEFORE=${_prism_order_fixtures}/specular_layering_openpbr.usda^${_prism_order_fixtures}/specular_layering_openpbr.usda|-specular-layering^${_prism_order_fixtures}/specular_layering_standard.usda"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/materials/material_order.cmake")
        set_tests_properties(prism_material_order_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu" LABELS cpu TIMEOUT 600)
    endif()
    # Rough diffuse (libbsdf's Oren-Nayar) stays finite near normal incidence.
    add_executable(prism_rough_diffuse_finite_test tests/unit/materials/rough_diffuse_finite.cpp)
    target_link_libraries(prism_rough_diffuse_finite_test PRIVATE prism)
    add_test(NAME prism_rough_diffuse_finite_test COMMAND prism_rough_diffuse_finite_test)
    set_tests_properties(prism_rough_diffuse_finite_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # The normal-mapped BSDF calls' flat-surface override is undone on every
    # return (the CPU class, and the GPU functions' source).
    add_executable(prism_shading_geometry_restore_test tests/unit/materials/shading_geometry_restore.cpp)
    target_link_libraries(prism_shading_geometry_restore_test PRIVATE prism)
    add_test(NAME prism_shading_geometry_restore_test COMMAND prism_shading_geometry_restore_test
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu/gpu_mdl_shading.hlsl")
    set_tests_properties(prism_shading_geometry_restore_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
    # bump and heighttonormal over a computed height follow its gradient.
    add_executable(prism_height_gradient_test tests/unit/materials/height_gradient.cpp)
    target_link_libraries(prism_height_gradient_test PRIVATE prism)
    add_test(NAME prism_height_gradient_test COMMAND prism_height_gradient_test)
    set_tests_properties(prism_height_gradient_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # Opaque surfaces keep their base colour (the Cornell box's walls), per channel.
    add_executable(prism_material_albedo_test tests/unit/materials/material_albedo.cpp)
    target_link_libraries(prism_material_albedo_test PRIVATE prism)
    add_test(NAME prism_material_albedo_test COMMAND prism_material_albedo_test)
    set_tests_properties(prism_material_albedo_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # A comma decimal locale (as Qt hosts set it) leaves materials' colours intact.
    add_executable(prism_mdl_locale_test tests/unit/materials/mdl_locale.cpp)
    target_link_libraries(prism_mdl_locale_test PRIVATE prism)
    foreach(_mode IN ITEMS global thread)
        add_test(NAME prism_mdl_locale_${_mode}_test COMMAND prism_mdl_locale_test ${_mode})
        set_tests_properties(prism_mdl_locale_${_mode}_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77
            FAIL_REGULAR_EXPRESSION "failed to convert floating literal")
    endforeach()
    # Repaired dielectrics keep the library's class parameters and code size (CPU, no device).
    add_executable(prism_dielectric_program_size_test tests/unit/materials/dielectric_program_size.cpp)
    target_link_libraries(prism_dielectric_program_size_test PRIVATE PrismRT::core)
    add_test(NAME prism_dielectric_program_size_test COMMAND prism_dielectric_program_size_test)
    set_tests_properties(prism_dielectric_program_size_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # Materials differing only in a primvar name are separate GPU programs.
    add_executable(prism_gpu_program_primvar_names_test tests/unit/materials/gpu_program_primvar_names_test.cpp)
    target_link_libraries(prism_gpu_program_primvar_names_test PRIVATE PrismRT::core)
    add_test(NAME prism_gpu_program_primvar_names_test COMMAND prism_gpu_program_primvar_names_test)
    set_tests_properties(prism_gpu_program_primvar_names_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77)
    # Developer tool: compile stage times, class parameters and GPU code size per document.
    add_executable(prism_material_prune_probe tests/unit/materials/material_prune_probe.cpp)
    target_link_libraries(prism_material_prune_probe PRIVATE PrismRT::core)
endif()
# The CLI must exit cleanly: process-wide caches holding MDL handles once outlived
# libmdl_sdk and crashed in static destruction after the image was written.
set(_prism_cli_exit_devices cpu)
if(PRISM_ENABLE_VULKAN)
    list(APPEND _prism_cli_exit_devices vulkan)
endif()
foreach(_device IN LISTS _prism_cli_exit_devices)
    add_test(NAME prism_cli_clean_exit_${_device}
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda"
            --camera /World/Camera --width 32 --height 32 --spp 2 ${_prism_fixed_sampling} --device ${_device}
            --output "${CMAKE_BINARY_DIR}/cli_clean_exit_${_device}.png")
    set_tests_properties(prism_cli_clean_exit_${_device} PROPERTIES
        ENVIRONMENT "${_prism_test_environment}")
endforeach()
# A scene file whose extension only an OpenUSD file-format plugin knows goes to the USD loader.
add_library(prism_test_sdf_format SHARED tests/sdf_test_format/test_format.cpp)
target_include_directories(prism_test_sdf_format PRIVATE ${PXR_INCLUDE_DIRS})
target_link_libraries(prism_test_sdf_format PRIVATE ${PXR_LIBRARIES})
set_target_properties(prism_test_sdf_format PROPERTIES PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/sdf_test_format>"
    LIBRARY_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/sdf_test_format>")
# plugInfo.json names the library relative to itself, the same file for every configuration.
set(PRISM_TEST_FORMAT_LIB "$<TARGET_FILE_NAME:prism_test_sdf_format>")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/tests/sdf_test_format/plugInfo.json.in" _prism_plug_info)
string(REPLACE "@PRISM_TEST_FORMAT_LIB@" "${PRISM_TEST_FORMAT_LIB}" _prism_plug_info "${_prism_plug_info}")
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/sdf_test_format/plugInfo.json" CONTENT "${_prism_plug_info}")
add_test(NAME prism_cli_scene_formats_test
    COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
        -DPLUGIN_DIR=${CMAKE_BINARY_DIR}/sdf_test_format
        -DWORK_DIR=${CMAKE_BINARY_DIR}/cli_scene_formats
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_scene_formats.cmake)
set_tests_properties(prism_cli_scene_formats_test PROPERTIES
    ENVIRONMENT "${_prism_test_environment}")
if(PRISM_ENABLE_VULKAN)
    add_test(NAME prism_cli_gpu_failure_vulkan
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
            -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
            -DOUTPUT=${CMAKE_BINARY_DIR}/cli_gpu_failure.png
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_gpu_failure.cmake)
    set_tests_properties(prism_cli_gpu_failure_vulkan PROPERTIES
        ENVIRONMENT "${_prism_test_environment}")
    # A kernel that cannot be compiled stops an explicitly chosen device; auto warns and renders on the CPU.
    add_test(NAME prism_cli_gpu_kernel_failure_vulkan
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
            -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
            -DOUTPUT=${CMAKE_BINARY_DIR}/cli_gpu_kernel_failure.png
            -DCACHE=${CMAKE_BINARY_DIR}/cli_gpu_kernel_failure_cache -DDEVICE=vulkan
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_gpu_kernel_failure.cmake)
    set_tests_properties(prism_cli_gpu_kernel_failure_vulkan PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
    add_test(NAME prism_cli_gpu_shader_failure_vulkan
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
            -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
            -DOUTPUT=${CMAKE_BINARY_DIR}/cli_gpu_shader_failure.png
            -DCACHE=${CMAKE_BINARY_DIR}/cli_gpu_shader_failure_cache -DDEVICE=vulkan
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_gpu_shader_failure.cmake)
    set_tests_properties(prism_cli_gpu_shader_failure_vulkan PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
    # A scene that does not fit in the device's memory (test hooks), in the CLI and in Hydra.
    set(_prism_memory_hydra)
    if(TARGET prism_hydra_render)
        set(_prism_memory_hydra -DHYDRA_RENDER=$<TARGET_FILE:prism_hydra_render>)
    endif()
    add_test(NAME prism_cli_gpu_memory_exhaustion_vulkan
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> ${_prism_memory_hydra} -DDEVICE=vulkan
            -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
            -DOUTPUT=${CMAKE_BINARY_DIR}/cli_gpu_memory_exhaustion.exr
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_gpu_memory_exhaustion.cmake)
    set_tests_properties(prism_cli_gpu_memory_exhaustion_vulkan PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" LABELS gpu TIMEOUT 600)
    if(TARGET prism_hydra_render AND TARGET prism_compare_images)
        add_test(NAME prism_hydra_gpu_memory_motion_vulkan
            COMMAND ${CMAKE_COMMAND} -DRENDER=$<TARGET_FILE:prism_hydra_render>
                -DCOMPARE=$<TARGET_FILE:prism_compare_images> -DDEVICE=vulkan
                -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/motion_deform.usda
                -DOUT=${CMAKE_BINARY_DIR}/hydra_gpu_memory_motion_vulkan
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/gpu_memory_motion.cmake)
        set_tests_properties(prism_hydra_gpu_memory_motion_vulkan PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" LABELS gpu TIMEOUT 600)
        add_test(NAME prism_hydra_gpu_submission_failure_vulkan
            COMMAND ${CMAKE_COMMAND} -DRENDER=$<TARGET_FILE:prism_hydra_render> -DDEVICE=vulkan
                -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
                -DPRISMRT=$<TARGET_FILE:PrismRT> -DSTREAMING=${CMAKE_BINARY_DIR}/hydra/streaming/streaming.usda
                -DOUT=${CMAKE_BINARY_DIR}/hydra_gpu_submission_failure_vulkan
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/gpu_submission_failure.cmake)
        set_tests_properties(prism_hydra_gpu_submission_failure_vulkan PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" LABELS gpu FIXTURES_REQUIRED prism_streaming_fixture TIMEOUT 600)
    endif()
    add_test(NAME prism_cli_gpu_size_limit_vulkan
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
            -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
            -DOUTPUT=${CMAKE_BINARY_DIR}/cli_gpu_size_limit.png
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_gpu_size_limit.cmake)
    set_tests_properties(prism_cli_gpu_size_limit_vulkan PROPERTIES
        ENVIRONMENT "${_prism_test_environment}")
    add_test(NAME prism_cli_gpu_timeout_vulkan
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
            -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
            -DOUTPUT=${CMAKE_BINARY_DIR}/cli_gpu_timeout.png
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_gpu_timeout.cmake)
    set_tests_properties(prism_cli_gpu_timeout_vulkan PROPERTIES
        ENVIRONMENT "${_prism_test_environment}")
    # The fallback image is compared with a CPU render (prism_compare_images
    # is built with the Hydra tools; without it the comparison is skipped).
    set(_prism_device_lost_compare)
    if(TARGET prism_compare_images)
        set(_prism_device_lost_compare -DCOMPARE=$<TARGET_FILE:prism_compare_images>)
    endif()
    add_test(NAME prism_cli_gpu_device_lost_vulkan
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> ${_prism_device_lost_compare}
            -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
            -DOUTPUT=${CMAKE_BINARY_DIR}/cli_gpu_device_lost.png
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_gpu_device_lost.cmake)
    set_tests_properties(prism_cli_gpu_device_lost_vulkan PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
    if(TARGET prism_hydra_render AND TARGET prism_compare_images)
        add_test(NAME prism_hydra_gpu_device_lost_vulkan
            COMMAND ${CMAKE_COMMAND} -DRENDER=$<TARGET_FILE:prism_hydra_render>
                -DCOMPARE=$<TARGET_FILE:prism_compare_images>
                -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
                -DOUT=${CMAKE_BINARY_DIR}/hydra_gpu_device_lost
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/gpu_device_lost.cmake)
        set_tests_properties(prism_hydra_gpu_device_lost_vulkan PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" TIMEOUT 900)
    endif()
    if(PRISM_ENABLE_VK_OIDN)
        add_test(NAME prism_cli_gpu_denoise_fallback_vulkan
            COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
                -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
                -DOUTPUT=${CMAKE_BINARY_DIR}/cli_gpu_denoise_fallback.exr
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_gpu_denoise_fallback.cmake)
        set_tests_properties(prism_cli_gpu_denoise_fallback_vulkan PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" TIMEOUT 600)
    endif()
    if(PRISM_ENABLE_VK_OIDN AND TARGET prism_compare_images)
        # The resolve pass stores non-finite input as 0 (guides-only layout,
        # then the four-entry one).
        foreach(_variant IN ITEMS "" _four_entry)
            set(_guides_only 1)
            if(_variant)
                set(_guides_only 0)
            endif()
            add_test(NAME prism_cli_gpu_denoise_nonfinite_vulkan${_variant}
                COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
                    -DCOMPARE=$<TARGET_FILE:prism_compare_images> -DGUIDES_ONLY=${_guides_only}
                    -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
                    -DOUTPUT=${CMAKE_BINARY_DIR}/cli_gpu_denoise_nonfinite${_variant}
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_gpu_denoise_nonfinite.cmake)
            set_tests_properties(prism_cli_gpu_denoise_nonfinite_vulkan${_variant} PROPERTIES
                ENVIRONMENT "${_prism_test_environment}" TIMEOUT 600)
        endforeach()
    endif()
    # The CLI exits while its device is destroyed on a teardown thread:
    # it waits for it, or (exit wait exceeded) exits without it.
    add_test(NAME prism_cli_teardown_exit_vulkan
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
            -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
            -DOUTPUT=${CMAKE_BINARY_DIR}/cli_teardown_exit.png
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_teardown_exit.cmake)
    set_tests_properties(prism_cli_teardown_exit_vulkan PROPERTIES
        ENVIRONMENT "${_prism_test_environment}")
endif()
if(PRISM_ENABLE_METAL)
    # PrepareAhead beside the bound scene, the largest buffer and the largest
    # texture side (tests/unit/devices/metal_device_limits_test.cpp).
    add_executable(prism_metal_device_limits_test tests/unit/devices/metal_device_limits_test.cpp)
    target_link_libraries(prism_metal_device_limits_test PRIVATE PrismRT::core)
    add_test(NAME prism_metal_device_limits_test COMMAND prism_metal_device_limits_test)
    set_tests_properties(prism_metal_device_limits_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
        SKIP_RETURN_CODE 77)
    # As on Vulkan, and with a kernel library Metal cannot load.
    add_test(NAME prism_cli_gpu_kernel_failure_metal
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
            -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
            -DOUTPUT=${CMAKE_BINARY_DIR}/cli_gpu_kernel_failure_metal.png
            -DCACHE=${CMAKE_BINARY_DIR}/cli_gpu_kernel_failure_metal_cache -DDEVICE=metal
            "-DDXC=${PRISM_DXC_EXECUTABLE}"
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_gpu_kernel_failure.cmake)
    set_tests_properties(prism_cli_gpu_kernel_failure_metal PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
    # As on Vulkan: a scene that does not fit in the device's memory.
    set(_prism_memory_hydra)
    if(TARGET prism_hydra_render)
        set(_prism_memory_hydra -DHYDRA_RENDER=$<TARGET_FILE:prism_hydra_render>)
    endif()
    add_test(NAME prism_cli_gpu_memory_exhaustion_metal
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> ${_prism_memory_hydra} -DDEVICE=metal
            -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
            -DOUTPUT=${CMAKE_BINARY_DIR}/cli_gpu_memory_exhaustion_metal.exr
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_gpu_memory_exhaustion.cmake)
    set_tests_properties(prism_cli_gpu_memory_exhaustion_metal PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" LABELS gpu TIMEOUT 600)
    if(TARGET prism_hydra_render AND TARGET prism_compare_images)
        add_test(NAME prism_hydra_gpu_memory_motion_metal
            COMMAND ${CMAKE_COMMAND} -DRENDER=$<TARGET_FILE:prism_hydra_render>
                -DCOMPARE=$<TARGET_FILE:prism_compare_images> -DDEVICE=metal
                -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/motion_deform.usda
                -DOUT=${CMAKE_BINARY_DIR}/hydra_gpu_memory_motion_metal
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/gpu_memory_motion.cmake)
        set_tests_properties(prism_hydra_gpu_memory_motion_metal PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" LABELS gpu TIMEOUT 600)
        add_test(NAME prism_hydra_gpu_submission_failure_metal
            COMMAND ${CMAKE_COMMAND} -DRENDER=$<TARGET_FILE:prism_hydra_render> -DDEVICE=metal
                -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
                -DOUT=${CMAKE_BINARY_DIR}/hydra_gpu_submission_failure_metal
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/gpu_submission_failure.cmake)
        set_tests_properties(prism_hydra_gpu_submission_failure_metal PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" LABELS gpu TIMEOUT 600)
    endif()
    # As on Vulkan: a lost device (in the CLI and in Hydra, where the
    # automatic device is Metal), and a failed GPU denoise.
    set(_prism_metal_lost_compare)
    if(TARGET prism_compare_images)
        set(_prism_metal_lost_compare -DCOMPARE=$<TARGET_FILE:prism_compare_images>)
    endif()
    add_test(NAME prism_cli_gpu_device_lost_metal
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> ${_prism_metal_lost_compare}
            -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
            -DOUTPUT=${CMAKE_BINARY_DIR}/cli_gpu_device_lost_metal.png -DDEVICE=metal
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_gpu_device_lost.cmake)
    set_tests_properties(prism_cli_gpu_device_lost_metal PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
    if(TARGET prism_hydra_render AND TARGET prism_compare_images AND NOT PRISM_ENABLE_VULKAN)
        add_test(NAME prism_hydra_gpu_device_lost_metal
            COMMAND ${CMAKE_COMMAND} -DRENDER=$<TARGET_FILE:prism_hydra_render>
                -DCOMPARE=$<TARGET_FILE:prism_compare_images> -DBACKEND=Metal
                -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
                -DOUT=${CMAKE_BINARY_DIR}/hydra_gpu_device_lost_metal
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/gpu_device_lost.cmake)
        set_tests_properties(prism_hydra_gpu_device_lost_metal PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" TIMEOUT 900)
    endif()
    if(PRISM_ENABLE_OIDN)
        add_test(NAME prism_cli_gpu_denoise_fallback_metal
            COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
                -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
                -DOUTPUT=${CMAKE_BINARY_DIR}/cli_gpu_denoise_fallback_metal.exr -DDEVICE=metal
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_gpu_denoise_fallback.cmake)
        set_tests_properties(prism_cli_gpu_denoise_fallback_metal PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" TIMEOUT 600)
    endif()
    if(PRISM_METAL_SHADER_CONVERTER AND PRISM_METAL_SPIRV_CROSS)
        # Without the shader converter's library, the Metal device renders on its SPIRV-Cross path.
        add_test(NAME prism_cli_metal_without_converter
            COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
                -DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda
                -DOUTPUT=${CMAKE_BINARY_DIR}/cli_metal_without_converter.exr
                -DCACHE=${CMAKE_BINARY_DIR}/cli_metal_without_converter_cache
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_metal_without_converter.cmake)
        # PRISM_DEVICE=metal labels it a GPU test (the script unsets it).
        set_tests_properties(prism_cli_metal_without_converter PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=metal" TIMEOUT 300)
    endif()
endif()
# PRISM_RENDER_PROFILE prints the stages of a CPU render and leaves its
# image unchanged.
foreach(_profile 0 1)
    add_test(NAME prism_render_profile_${_profile}
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda"
            --camera /World/Camera --width 48 --height 32 --spp 4 ${_prism_fixed_sampling} --device cpu
            --output "${CMAKE_BINARY_DIR}/render_profile_${_profile}.exr")
    set_tests_properties(prism_render_profile_${_profile} PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_RENDER_PROFILE=${_profile}"
        FIXTURES_SETUP prism_render_profile)
endforeach()
set_tests_properties(prism_render_profile_1 PROPERTIES
    PASS_REGULAR_EXPRESSION "Render profile .*sample \\(total\\) +6144 .*MDL prepare")
set_tests_properties(prism_render_profile_0 PROPERTIES FAIL_REGULAR_EXPRESSION "Render profile")
if(TARGET prism_compare_images)
    add_test(NAME prism_render_profile_image_test
        COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/render_profile_0.exr"
            "${CMAKE_BINARY_DIR}/render_profile_1.exr" --exact)
    set_tests_properties(prism_render_profile_image_test PROPERTIES FIXTURES_REQUIRED prism_render_profile)
endif()
# --time-limit / prism:sampling:timeLimitSeconds: a sample count no render reaches
# stops at the limit, in both frontends (docs/hydra_settings.md).
add_test(NAME prism_cli_time_limit
    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda"
        --camera /World/Camera --width 32 --height 32 --spp 100000000 --adaptive-threshold 0
        --time-limit 2 --device cpu --output "${CMAKE_BINARY_DIR}/cli_time_limit.exr")
set_tests_properties(prism_cli_time_limit PROPERTIES ENVIRONMENT "${_prism_test_environment}"
    PASS_REGULAR_EXPRESSION "stopped by the time limit" TIMEOUT 120)
# The former cpu-reference device is rejected with a plain message.
add_test(NAME prism_cli_cpu_reference_removed
    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda"
        --camera /World/Camera --device cpu-reference --output "${CMAKE_BINARY_DIR}/cli_cpu_reference.exr")
set_tests_properties(prism_cli_cpu_reference_removed PROPERTIES ENVIRONMENT "${_prism_test_environment}"
    PASS_REGULAR_EXPRESSION "the cpu-reference device was removed; use cpu")
# A prism: attribute of the render settings prim that no setting uses (a
# setting named without its group) is a warning naming it, and an error
# with --strict.
add_test(NAME prism_cli_unknown_setting
    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/unknown_setting.usda"
        --spp 1 --adaptive-threshold 0 --device cpu --output "${CMAKE_BINARY_DIR}/cli_unknown_setting.exr")
set_tests_properties(prism_cli_unknown_setting PROPERTIES ENVIRONMENT "${_prism_test_environment}"
    PASS_REGULAR_EXPRESSION "unknown render setting prism:maxDepth; ignored"
    FAIL_REGULAR_EXPRESSION "unknown render setting prism:paths")
add_test(NAME prism_cli_unknown_setting_strict
    COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/unknown_setting.usda"
        --spp 1 --adaptive-threshold 0 --device cpu --strict
        --output "${CMAKE_BINARY_DIR}/cli_unknown_setting_strict.exr")
set_tests_properties(prism_cli_unknown_setting_strict PROPERTIES ENVIRONMENT "${_prism_test_environment}"
    WILL_FAIL TRUE)
# The settings table: grouped keys, unique, in group order.
add_executable(prism_render_setting_table_test tests/unit/sdk/render_setting_table_test.cpp)
add_test(NAME prism_render_setting_table_test COMMAND prism_render_setting_table_test)
# prism::usd::ResolveRenderSettings through the public headers: an authored
# RenderSettings prim's view, products, purposes and prism:* values, ApplyTo,
# and the errors.
add_executable(prism_render_settings_resolver_test tests/unit/sdk/render_settings_resolver_test.cpp)
target_link_libraries(prism_render_settings_resolver_test PRIVATE prism prism_usd ${PXR_LIBRARIES})
add_test(NAME prism_render_settings_resolver_test COMMAND prism_render_settings_resolver_test)
set_tests_properties(prism_render_settings_resolver_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
    PASS_REGULAR_EXPRESSION "render settings resolver: ok")
# Settings shared by every front end through the public API: the output space
# of ColorOptions and the cameras, camera shutters of usd::LoadOptions.
if(TARGET prism_usd)
    add_executable(prism_usd_load_settings_test tests/unit/sdk/usd_load_settings_test.cpp)
    target_link_libraries(prism_usd_load_settings_test PRIVATE prism prism_usd)
    add_test(NAME prism_usd_load_settings_test COMMAND prism_usd_load_settings_test)
    set_tests_properties(prism_usd_load_settings_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
        SKIP_RETURN_CODE 77 TIMEOUT 600)
endif()

# The command line's product writer and --env / --env-color through the SDK
# (prism::usd::WriteProduct, prism::EnvironmentFromFile, ConstantEnvironment).
add_executable(prism_cli_equivalents_test tests/unit/sdk/cli_equivalents_test.cpp)
target_link_libraries(prism_cli_equivalents_test PRIVATE prism prism_usd prism_io OpenImageIO::OpenImageIO)
add_test(NAME prism_cli_equivalents_test COMMAND prism_cli_equivalents_test
    "${CMAKE_BINARY_DIR}/cli_equivalents" "${CMAKE_CURRENT_SOURCE_DIR}/tests/gltf/studio_env.hdr")
set_tests_properties(prism_cli_equivalents_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
    PASS_REGULAR_EXPRESSION "cli equivalents: ok")
# Images from memory (Scene::setImage): texel-exact
# renders of registered float32, float16 and uint8 images, the same name in
# two scenes, replacing and removing, strict mode and cleanup.
add_executable(prism_scene_image_test tests/unit/scene/scene_image_test.cpp)
target_link_libraries(prism_scene_image_test PRIVATE prism prism_io)
add_test(NAME prism_scene_image_test COMMAND prism_scene_image_test)
set_tests_properties(prism_scene_image_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
    SKIP_RETURN_CODE 77 TIMEOUT 600)
# Strict mode (docs/hydra_settings.md): the scene API checks (a material that fails
# to compile, a missing and an unreadable texture), then the CLI's --strict
# on a USD, a glTF and an OBJ scene.
# PRISM_THREADS / --threads / Limits::threads (docs/hydra_settings.md, "Thread
# count"): the limit is honoured and the image does not change.
add_executable(prism_threads_test tests/unit/sdk/threads_test.cpp)
target_link_libraries(prism_threads_test PRIVATE prism TBB::tbb)
add_test(NAME prism_threads_test COMMAND prism_threads_test)
set_tests_properties(prism_threads_test PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300
    RUN_SERIAL TRUE) # it compares CPU and wall time
# The version and build information (include/prism/version.h), and the CLI's
# --version and header.
add_executable(prism_version_test tests/unit/sdk/version_test.cpp)
target_link_libraries(prism_version_test PRIVATE prism)
target_compile_definitions(prism_version_test PRIVATE PRISM_EXPECTED_VERSION="${PRISM_VERSION_STRING}")
add_test(NAME prism_version_test COMMAND prism_version_test)
set_tests_properties(prism_version_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
# The same checks run from a directory holding another library under the SDK's
# name: the one under MDL_SDK_ROOT must still be the one loaded.
set(_prism_planted_mdl_dir "${CMAKE_CURRENT_BINARY_DIR}/tests/planted_mdl_sdk")
if(WIN32)
    set(_prism_planted_mdl_suffix ".dll")
else()
    set(_prism_planted_mdl_suffix ".so")
endif()
add_library(prism_test_planted_mdl_sdk MODULE tests/unit/sdk/planted_mdl_sdk.cpp)
set_target_properties(prism_test_planted_mdl_sdk PROPERTIES
    PREFIX "" OUTPUT_NAME "libmdl_sdk" SUFFIX "${_prism_planted_mdl_suffix}"
    LIBRARY_OUTPUT_DIRECTORY "$<1:${_prism_planted_mdl_dir}>"
    RUNTIME_OUTPUT_DIRECTORY "$<1:${_prism_planted_mdl_dir}>")
add_dependencies(prism_version_test prism_test_planted_mdl_sdk)
add_test(NAME prism_version_planted_mdl_sdk_test COMMAND prism_version_test
    WORKING_DIRECTORY "${_prism_planted_mdl_dir}")
set_tests_properties(prism_version_planted_mdl_sdk_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
add_test(NAME prism_cli_version_test
    COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> -DVERSION=${PRISM_VERSION_STRING}
        -DCITATION=${CMAKE_CURRENT_SOURCE_DIR}/CITATION.cff
        -DOUTPUT=${CMAKE_BINARY_DIR}/cli_version "-DMDL_SDK_DIR=${MDL_SDK_DIR}"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_version.cmake)
set_tests_properties(prism_cli_version_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
# A device named by the flag or PRISM_DEVICE that cannot be created stops the CLI; auto warns
# and renders on the CPU.
add_test(NAME prism_cli_explicit_device_test
    COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
        "-DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda"
        "-DOUTPUT=${CMAKE_BINARY_DIR}/cli_explicit_device.exr"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_explicit_device.cmake")
set_tests_properties(prism_cli_explicit_device_test PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
add_test(NAME prism_cli_refused_curves_test
    COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
        "-DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/curves_refused.usda"
        "-DOUTPUT=${CMAKE_BINARY_DIR}/cli_refused_curves.exr"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_refused_curves.cmake")
set_tests_properties(prism_cli_refused_curves_test PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
# Folded class compiles keep the class compile's image (tests/unit/materials/fold_modes_images.cmake):
# a UDIM texture read through a primvar reader, texture coordinate sets by name.
if(TARGET prism_compare_images)
    foreach(_case "udim:tests/gpu/fixtures/udim/udim_tiles.usda" "texcoord_sets:tests/hydra/fixtures/texcoord_sets.usda")
        string(REPLACE ":" ";" _parts "${_case}")
        list(GET _parts 0 _name)
        list(GET _parts 1 _scene)
        add_test(NAME prism_fold_modes_images_${_name}
            COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> -DCOMPARE=$<TARGET_FILE:prism_compare_images>
                "-DSCENE=${CMAKE_SOURCE_DIR}/${_scene}" "-DOUTPUT=${CMAKE_BINARY_DIR}/fold_modes/${_name}"
                -P "${CMAKE_SOURCE_DIR}/tests/unit/materials/fold_modes_images.cmake")
        set_tests_properties(prism_fold_modes_images_${_name} PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" TIMEOUT 600)
    endforeach()
endif()
# One program per MDL class (--compile-mode shared): what the materials of a class keep, and the programs
# of USD template groups (pruned constants are template values), of USD materials on their own, and of glTF.
add_executable(prism_class_sharing_test tests/unit/materials/class_sharing_test.cpp)
target_link_libraries(prism_class_sharing_test PRIVATE PrismRT::core)
add_test(NAME prism_class_sharing_test COMMAND prism_class_sharing_test)
set_tests_properties(prism_class_sharing_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
add_executable(prism_shared_class_edits_test tests/unit/materials/shared_class_edits_test.cpp)
target_link_libraries(prism_shared_class_edits_test PRIVATE PrismRT::core)
add_test(NAME prism_shared_class_edits_test COMMAND prism_shared_class_edits_test)
set_tests_properties(prism_shared_class_edits_test PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
# The shapes converted ahead of the material compiles are the ones the commit takes.
add_test(NAME prism_shapes_ahead_cornell
    COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> "-DOUTPUT=${CMAKE_BINARY_DIR}/shapes_ahead/cornell"
        -DCONVERTED=8 "-DARGS=--scene ${CMAKE_SOURCE_DIR}/assets/scenes/CornellBox.usda --camera /World/Camera"
        -P "${CMAKE_SOURCE_DIR}/tests/unit/scene/shapes_ahead.cmake")
set_tests_properties(prism_shapes_ahead_cornell PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
if(TARGET prism_compare_images)
    function(prism_add_shared_programs_test name)
        add_test(NAME prism_shared_programs_${name}
            COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> -DCOMPARE=$<TARGET_FILE:prism_compare_images>
                "-DOUTPUT=${CMAKE_BINARY_DIR}/shared_programs/${name}" ${ARGN}
                -P "${CMAKE_SOURCE_DIR}/tests/unit/materials/shared_programs.cmake")
        set_tests_properties(prism_shared_programs_${name} PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" TIMEOUT 600)
    endfunction()
    prism_add_shared_programs_test(in_one_weekend -DAUTO=3 -DSHARED=2 -DBINDINGS=456 -DTOLERANCE=5e-3
        "-DARGS=--scene ${CMAKE_SOURCE_DIR}/assets/scenes/InOneWeekend.usda --camera /World/Camera")
    prism_add_shared_programs_test(cornell -DAUTO=2 -DSHARED=2 -DBINDINGS=2 -DTOLERANCE=1e-8
        "-DARGS=--scene ${CMAKE_SOURCE_DIR}/assets/scenes/CornellBox.usda --camera /World/Camera")
    prism_add_shared_programs_test(coverage -DAUTO=7 -DSHARED=3 -DTOLERANCE=1e-3
        "-DARGS=--scene ${CMAKE_SOURCE_DIR}/tests/gpu/fixtures/material_coverage_gallery.usda --camera /World/Camera")
    prism_add_shared_programs_test(prune -DAUTO=11 -DSHARED=6 -DTOLERANCE=1e-3
        "-DARGS=--scene ${CMAKE_SOURCE_DIR}/tests/gpu/fixtures/prune_gallery.usda --camera /World/Camera")
    prism_add_shared_programs_test(obj_pbr -DCLASS=4 -DAUTO=3 -DSHARED=3 -DTOLERANCE=1e-4
        "-DARGS=--scene ${CMAKE_SOURCE_DIR}/tests/obj/pbr.obj --env ${CMAKE_SOURCE_DIR}/tests/gltf/studio_env.hdr --camera-position 0,0,6 --camera-target 0,0,0")
    prism_add_shared_programs_test(gltf_spheres -DCLASS=2 -DAUTO=1 -DSHARED=1 -DTOLERANCE=1e-5
        "-DARGS=--scene ${CMAKE_SOURCE_DIR}/tests/gltf/metal_rough_spheres.gltf --env ${CMAKE_SOURCE_DIR}/tests/gltf/studio_env.hdr --camera-position 0,0,12 --camera-target 0,0,0")
endif()
# Textures whose alpha is their material's cutout (material/materialx/cutout_textures.h).
add_executable(prism_cutout_textures_test tests/unit/materials/cutout_textures.cpp)
target_link_libraries(prism_cutout_textures_test PRIVATE PrismRT::core)
add_test(NAME prism_cutout_textures_test COMMAND prism_cutout_textures_test)
set_tests_properties(prism_cutout_textures_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
# The material planner and layout rules (PRISM_VULKAN_CALLABLES),
# without a device.
add_executable(prism_material_planner_test tests/unit/materials/planner_test.cpp)
target_link_libraries(prism_material_planner_test PRIVATE PrismRT::core)
add_test(NAME prism_material_planner_test COMMAND prism_material_planner_test)
set_tests_properties(prism_material_planner_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
# The process-wide sharing of DXC compiles between devices, without a device.
add_executable(prism_shared_compiles_test tests/unit/devices/shared_compiles_test.cpp)
# std::thread needs libpthread before glibc 2.34.
find_package(Threads REQUIRED)
target_link_libraries(prism_shared_compiles_test PRIVATE Threads::Threads)
add_test(NAME prism_shared_compiles_test COMMAND prism_shared_compiles_test)
# A link unit's reuse of kept and stored translations, without the SDK.
add_executable(prism_link_unit_reuse_test tests/unit/materials/link_unit_reuse_test.cpp)
add_test(NAME prism_link_unit_reuse_test COMMAND prism_link_unit_reuse_test)
# A commit's materials start together; the class observer (HLSL
# translation) runs beside the native code generation.
add_executable(prism_material_compile_order_test tests/unit/materials/material_compile_order_test.cpp)
target_link_libraries(prism_material_compile_order_test PRIVATE prism)
add_test(NAME prism_material_compile_order_test COMMAND prism_material_compile_order_test)
set_tests_properties(prism_material_compile_order_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
    SKIP_RETURN_CODE 77 TIMEOUT 300)
if(TARGET prism_compare_images)
    add_test(NAME prism_cli_threads
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
            "-DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda"
            "-DCAMERA=--camera /World/Camera" "-DOUTPUT=${CMAKE_BINARY_DIR}/cli_threads"
            -DCOMPARE=$<TARGET_FILE:prism_compare_images>
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_threads.cmake")
    set_tests_properties(prism_cli_threads PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
endif()
add_test(NAME prism_cli_profile
    COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
        "-DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda"
        "-DCAMERA=--camera /World/Camera" "-DOUTPUT=${CMAKE_BINARY_DIR}/cli_profile"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_profile.cmake")
set_tests_properties(prism_cli_profile PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
set(_prism_cpu_threads_compare)
if(TARGET prism_compare_images)
    set(_prism_cpu_threads_compare -DCOMPARE=$<TARGET_FILE:prism_compare_images>)
endif()
add_test(NAME prism_cli_cpu_threads
    COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
        "-DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda"
        "-DOUTPUT=${CMAKE_BINARY_DIR}/cli_cpu_threads" ${_prism_cpu_threads_compare}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_cpu_threads.cmake")
set_tests_properties(prism_cli_cpu_threads PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300
    SKIP_REGULAR_EXPRESSION "prism_cli_cpu_threads skipped")
if(TARGET prism_usd)
    add_executable(prism_early_prewarm_cache_test tests/unit/sdk/early_prewarm_cache_test.cpp)
    target_link_libraries(prism_early_prewarm_cache_test PRIVATE PrismRT::core prism_usd ${PXR_LIBRARIES})
    add_test(NAME prism_early_prewarm_cache_test COMMAND prism_early_prewarm_cache_test)
    set_tests_properties(prism_early_prewarm_cache_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
        SKIP_RETURN_CODE 77 TIMEOUT 300)
endif()
add_test(NAME prism_cli_cache_unusable
    COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
        "-DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/QuadTest.usda" "-DOUTPUT=${CMAKE_BINARY_DIR}/cli_cache_unusable"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_cache_unusable.cmake")
set_tests_properties(prism_cli_cache_unusable PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
add_test(NAME prism_cli_warnings
    COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
        "-DASSETS=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes" "-DTESTS=${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "-DOUTPUT=${CMAKE_BINARY_DIR}/cli_warnings"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_warnings.cmake")
set_tests_properties(prism_cli_warnings PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
add_test(NAME prism_cli_help_scene_formats COMMAND PrismRT --help)
set_tests_properties(prism_cli_help_scene_formats PROPERTIES ENVIRONMENT "${_prism_test_environment}"
    PASS_REGULAR_EXPRESSION "USD, glTF, GLB, OBJ; pbrt-v4 .*Mitsuba 3 .*docs/scene_plugins.md")
add_test(NAME prism_cli_errors
    COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
        "-DASSETS=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes" "-DTESTS=${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "-DOUTPUT=${CMAKE_BINARY_DIR}/cli_errors" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_errors.cmake")
set_tests_properties(prism_cli_errors PROPERTIES ENVIRONMENT "${_prism_test_environment}" TIMEOUT 300)
add_executable(prism_strict_mode_test tests/unit/scene/strict_mode_test.cpp)
target_link_libraries(prism_strict_mode_test PRIVATE prism)
add_test(NAME prism_strict_mode_test COMMAND prism_strict_mode_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/strict")
set_tests_properties(prism_strict_mode_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
    SKIP_RETURN_CODE 77)
set(_prism_strict_dir "${CMAKE_CURRENT_SOURCE_DIR}/tests/strict")
set(_prism_strict_usd --camera /World/Camera)
set(_prism_strict_view --camera-position 0,0,4 --camera-target 0,0,0 --env-color 1,1,1)
# <name>:<scene>:<material>:<file>; an empty material is a scene with no failure.
foreach(_case
        "usd_texture_missing:strict_texture_missing.usda:/World/Looks/Mat:./textures/missing.png"
        "usd_texture_unreadable:strict_texture_unreadable.usda:/World/Looks/Mat:./textures/garbage.png"
        "usd_mtlx_texture_missing:strict_mtlx_texture_missing.usda:/World/Looks/Mat:missing.png"
        "usd_mtlx_texture_anchored_missing:strict_mtlx_texture_anchored_missing.usda:/World/Looks/Mat:./no_such_texture.png"
        "usd_dome_missing:strict_dome_missing.usda:/World/Dome:./textures/missing_dome.exr"
        "usd_light_texture_missing:strict_light_texture_missing.usda:/World/PanelLight:./textures/missing_light.exr"
        "usd_udim_no_tiles:strict_udim_no_tiles.usda:/World/Looks/Mat:tile."
        "usd_surface_dangling:strict_usd_surface_dangling.usda:/World/Looks/Mat:/World/Looks/Mat/Gone"
        "usd_surface_other_renderer:strict_usd_surface_other_renderer.usda:/World/Looks/Mat:/World/Looks/Mat/Surface"
        "gltf_texture_missing:strict_gltf_texture_missing.gltf:panel:textures/missing.png"
        "gltf_texture_without_image:strict_gltf_texture_without_image.gltf:panel:texture 0"
        "obj_texture_missing:strict_obj_texture_missing.obj:panel:textures/missing.png"
        "usd_ok:strict_ok.usda::"
        "usd_surface_none:strict_usd_surface_none.usda::"
        "gltf_ok:strict_gltf_ok.gltf::"
        "obj_ok:strict_obj_ok.obj::")
    string(REPLACE ":" ";" _parts "${_case}")
    list(GET _parts 0 _name)
    list(GET _parts 1 _scene)
    list(GET _parts 2 _material)
    list(GET _parts 3 _file)
    if(_scene MATCHES "\\.usda$")
        set(_camera ${_prism_strict_usd})
    else()
        set(_camera ${_prism_strict_view})
    endif()
    string(REPLACE ";" " " _camera_text "${_camera}")
    set(_strict_args -DPRISMRT=$<TARGET_FILE:PrismRT> "-DSCENE=${_prism_strict_dir}/${_scene}"
        "-DCAMERA=${_camera_text}" "-DOUTPUT=${CMAKE_BINARY_DIR}/strict_${_name}")
    # What the default run renders around with exit status 0 (a dome or light texture that is
    # missing, a UDIM family without tiles, a surface without a shader for PrismRT): only --strict fails on it.
    if(_name MATCHES "^usd_(dome_missing|light_texture_missing|udim_no_tiles|surface_dangling|surface_other_renderer)$")
        list(APPEND _strict_args -DSTRICT_ONLY=1)
    endif()
    if(_material STREQUAL "")
        list(APPEND _strict_args -DEXPECT_OK=1)
        if(TARGET prism_compare_images)
            list(APPEND _strict_args -DCOMPARE=$<TARGET_FILE:prism_compare_images>)
        endif()
    else()
        list(APPEND _strict_args "-DEXPECT_MATERIAL=${_material}" "-DEXPECT_FILE=${_file}")
    endif()
    add_test(NAME prism_cli_strict_${_name}
        COMMAND ${CMAKE_COMMAND} ${_strict_args} -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_strict.cmake")
    set_tests_properties(prism_cli_strict_${_name} PROPERTIES ENVIRONMENT "${_prism_test_environment}"
        TIMEOUT 300)
endforeach()
# A USD material that fails to compile (bound to a mesh and a sphere): the CLI, which
# resolves its USD materials at the scene's commit, renders it with the magenta error
# material as the Hydra delegate does, writes its image and exits 1; --strict fails the run.
set(_prism_failed_usd_dir "${CMAKE_BINARY_DIR}/failed_usd_material")
set(_prism_failed_usd_args --scene "${_prism_strict_dir}/strict_usd_material_failed.usda" --camera /World/Camera
    --width 96 --height 64 --spp 16 --adaptive-threshold 0 --seed 0 --device cpu --no-progress)
string(REPLACE ";" " " _prism_failed_usd_text "${_prism_failed_usd_args}")
add_test(NAME prism_cli_failed_usd_material
    COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> "-DARGS=${_prism_failed_usd_text}"
        "-DOUTPUT=${_prism_failed_usd_dir}/cli.exr"
        "-DEXPECT=Failed to compile MaterialX material: /World/Looks/Broken"
        "-DSTRICT_MATERIAL=/World/Looks/Broken"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_expect_failed_materials.cmake")
set_tests_properties(prism_cli_failed_usd_material PROPERTIES
    ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${_prism_failed_usd_dir}/cache"
    FIXTURES_SETUP prism_failed_usd_material TIMEOUT 300)
if(TARGET prism_hydra_render AND TARGET prism_compare_images)
    add_test(NAME prism_cli_failed_usd_material_hydra
        COMMAND prism_hydra_render "${_prism_strict_dir}/strict_usd_material_failed.usda" /World/Camera
            "${_prism_failed_usd_dir}/hydra.exr" 96 64 16 --adaptive-threshold 0 --seed 0 --default-dome false)
    set_tests_properties(prism_cli_failed_usd_material_hydra PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu;PRISM_CACHE_DIR=${_prism_failed_usd_dir}/hydra_cache"
        FIXTURES_SETUP prism_failed_usd_material TIMEOUT 300)
    add_test(NAME prism_cli_failed_usd_material_match
        COMMAND prism_compare_images "${_prism_failed_usd_dir}/cli.exr" "${_prism_failed_usd_dir}/hydra.exr"
            --tolerance 0.01 --mean-tolerance 0.01)
    set_tests_properties(prism_cli_failed_usd_material_match PROPERTIES FIXTURES_REQUIRED prism_failed_usd_material)
endif()
# Surface outputs that lead to no shader PrismRT can use (unusable) fail the material: magenta in both front
# ends, and the CLI names each with its node and exits 1. Materials without a surface output for PrismRT (none)
# leave the displayColor and fail nothing. <scene>_reference.usda binds the expected materials.
set(_prism_surface_dir "${CMAKE_BINARY_DIR}/surface_outputs")
foreach(_case unusable none)
    set(_scene "${_prism_strict_dir}/strict_usd_surface_${_case}")
    set(_args --camera /World/Camera --width 96 --height 48 --spp 64 --adaptive-threshold 0 --seed 0
        --device cpu --no-progress)
    set(_environment "${_prism_test_environment};PRISM_DEVICE=cpu;PRISM_CACHE_DIR=${_prism_surface_dir}/cache_${_case}")
    if(_case STREQUAL "unusable")
        string(REPLACE ";" " " _text "--scene;${_scene}.usda;${_args}")
        add_test(NAME prism_cli_surface_unusable
            COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> "-DARGS=${_text}"
                "-DOUTPUT=${_prism_surface_dir}/unusable_cli.exr"
                "-DEXPECT=material /World/Looks/SameNode: its surface node /World/Looks/SameNode/Surface \\(ND_no_such_node\\) is not in the MaterialX libraries.*exit code is 1 because 6 materials"
                "-DSTRICT_MATERIAL=material /World/Looks/Universal: its surface node /World/Looks/Universal/Surface (NoSuchSurface)"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_expect_failed_materials.cmake")
    else()
        add_test(NAME prism_cli_surface_none
            COMMAND PrismRT --scene "${_scene}.usda" ${_args} --output "${_prism_surface_dir}/none_cli.exr")
    endif()
    add_test(NAME prism_cli_surface_${_case}_reference
        COMMAND PrismRT --scene "${_scene}_reference.usda" ${_args} --output "${_prism_surface_dir}/${_case}_reference.exr")
    set(_front_ends cli)
    if(TARGET prism_hydra_render)
        list(APPEND _front_ends hydra)
        add_test(NAME prism_hydra_surface_${_case}
            COMMAND prism_hydra_render "${_scene}.usda" /World/Camera "${_prism_surface_dir}/${_case}_hydra.exr"
                96 48 64 --adaptive-threshold 0 --seed 0 --default-dome false)
        set_tests_properties(prism_hydra_surface_${_case} PROPERTIES
            ENVIRONMENT "${_environment}" FIXTURES_SETUP prism_surface_${_case} TIMEOUT 300)
        if(_case STREQUAL "none")
            set_tests_properties(prism_hydra_surface_none PROPERTIES
                FAIL_REGULAR_EXPRESSION "materialFailures: [1-9]")
        endif()
    endif()
    set_tests_properties(prism_cli_surface_${_case} prism_cli_surface_${_case}_reference PROPERTIES
        ENVIRONMENT "${_environment}" FIXTURES_SETUP prism_surface_${_case} TIMEOUT 300)
    if(TARGET prism_compare_images)
        foreach(_front_end IN LISTS _front_ends)
            add_test(NAME prism_${_front_end}_surface_${_case}_match
                COMMAND prism_compare_images "${_prism_surface_dir}/${_case}_reference.exr"
                    "${_prism_surface_dir}/${_case}_${_front_end}.exr" --tolerance 0.01 --mean-tolerance 0.01)
            set_tests_properties(prism_${_front_end}_surface_${_case}_match PROPERTIES
                FIXTURES_REQUIRED prism_surface_${_case})
        endforeach()
    endif()
endforeach()
# A surface definition of the scene's own, from a .mtlx file: its material renders right, and a file that also
# holds materials leaves the ordinary ones beside it as they are. custom_surface_ordinary.usda is the reference.
# The exit status of the _material scene is not checked: it depends on the file's own materials.
set(_prism_custom_dir "${CMAKE_BINARY_DIR}/custom_surface")
foreach(_case custom_surface_ordinary custom_surface custom_surface_material)
    set(_scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_case}.usda")
    set(_environment "${_prism_test_environment};PRISM_DEVICE=cpu;PRISM_CACHE_DIR=${_prism_custom_dir}/cache_${_case}")
    set(_front_ends cli)
    add_test(NAME prism_cli_${_case}
        COMMAND PrismRT --scene "${_scene}" --camera /World/Camera --width 96 --height 64 --spp 64
            --adaptive-threshold 0 --seed 0 --device cpu --no-progress --output "${_prism_custom_dir}/${_case}_cli.exr")
    if(TARGET prism_hydra_render)
        list(APPEND _front_ends hydra)
        add_test(NAME prism_hydra_${_case}
            COMMAND prism_hydra_render "${_scene}" /World/Camera "${_prism_custom_dir}/${_case}_hydra.exr"
                96 64 64 --adaptive-threshold 0 --seed 0 --default-dome false)
    endif()
    foreach(_front_end IN LISTS _front_ends)
        set_tests_properties(prism_${_front_end}_${_case} PROPERTIES
            ENVIRONMENT "${_environment}_${_front_end}" FIXTURES_SETUP prism_${_front_end}_${_case} TIMEOUT 300)
        if(TARGET prism_compare_images)
            add_test(NAME prism_${_front_end}_${_case}_match
                COMMAND prism_compare_images "${_prism_custom_dir}/custom_surface_ordinary_cli.exr"
                    "${_prism_custom_dir}/${_case}_${_front_end}.exr" --tolerance 0.01 --mean-tolerance 0.01)
            set_tests_properties(prism_${_front_end}_${_case}_match PROPERTIES
                FIXTURES_REQUIRED "prism_cli_custom_surface_ordinary;prism_${_front_end}_${_case}")
        endif()
    endforeach()
endforeach()
set_tests_properties(prism_cli_custom_surface_material PROPERTIES PASS_REGULAR_EXPRESSION "Rendered 96x64")
# A missing texture degrades alike on every device: the CPU and the GPU devices render the
# image's default, and none fails the material.
set(_prism_missing_texture_args --scene "${_prism_strict_dir}/strict_mtlx_texture_anchored_missing.usda"
    --camera /World/Camera --width 64 --height 64 --spp 16 --adaptive-threshold 0 --seed 0 --no-progress)
set(_prism_missing_texture_devices cpu)
if(PRISM_ENABLE_VULKAN AND TARGET prism_compare_images)
    list(APPEND _prism_missing_texture_devices vulkan)
endif()
if(PRISM_ENABLE_METAL AND TARGET prism_compare_images)
    list(APPEND _prism_missing_texture_devices metal)
endif()
foreach(_device IN LISTS _prism_missing_texture_devices)
    add_test(NAME prism_missing_texture_${_device}_render
        COMMAND PrismRT ${_prism_missing_texture_args} --device ${_device}
            --output "${CMAKE_BINARY_DIR}/missing_texture/${_device}.exr")
    set_tests_properties(prism_missing_texture_${_device}_render PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/missing_texture/cache_${_device}"
        FIXTURES_SETUP prism_missing_texture_${_device}
        FAIL_REGULAR_EXPRESSION "magenta error material;MDL compile failed;cannot render the scene on the GPU")
endforeach()
foreach(_device IN LISTS _prism_missing_texture_devices)
    if(_device STREQUAL "cpu")
        continue()
    endif()
    add_test(NAME prism_missing_texture_${_device}_parity
        COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/missing_texture/cpu.exr"
            "${CMAKE_BINARY_DIR}/missing_texture/${_device}.exr" --tolerance 0.03 --mean-tolerance 0.01)
    set_tests_properties(prism_missing_texture_${_device}_parity PROPERTIES
        FIXTURES_REQUIRED "prism_missing_texture_cpu;prism_missing_texture_${_device}")
endforeach()
# The default of a missing image, or of an image read outside [0, 1] with constant address
# modes, converts into the working space once, from its own colour space (untagged: linear
# Rec.709; tagged lin_rec709 beside an srgb_texture file), so these scenes render as the same
# constant base_color, with the same samples.
set(_prism_missing_texture_cases
    "default_reference|texture_missing_default_reference.usda"
    "tagged|texture_missing_tagged.usda"
    "constant_address|texture_constant_address_default.usda")
foreach(_case IN LISTS _prism_missing_texture_cases)
    string(REPLACE "|" ";" _parts "${_case}")
    list(GET _parts 0 _name)
    list(GET _parts 1 _scene)
    add_test(NAME prism_missing_texture_${_name}_cpu_render
        COMMAND PrismRT --scene "${_prism_strict_dir}/${_scene}" --camera /World/Camera --width 64 --height 64
            --spp 16 --adaptive-threshold 0 --seed 0 --no-progress --device cpu
            --output "${CMAKE_BINARY_DIR}/missing_texture/${_name}.exr")
    set_tests_properties(prism_missing_texture_${_name}_cpu_render PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/missing_texture/cache_${_name}"
        FIXTURES_SETUP prism_missing_texture_${_name}
        FAIL_REGULAR_EXPRESSION "magenta error material;MDL compile failed")
endforeach()
if(TARGET prism_compare_images)
    foreach(_image IN ITEMS cpu tagged constant_address)
        set(_fixture prism_missing_texture_${_image})
        add_test(NAME prism_missing_texture_${_image}_default
            COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/missing_texture/default_reference.exr"
                "${CMAKE_BINARY_DIR}/missing_texture/${_image}.exr" --tolerance 0.002 --mean-tolerance 0.0005)
        set_tests_properties(prism_missing_texture_${_image}_default PROPERTIES
            FIXTURES_REQUIRED "prism_missing_texture_default_reference;${_fixture}")
    endforeach()
endif()

# MIS against BSDF sampling alone for a rough metal whose microfacet lobe has a multiple-scattering
# part: the density an evaluation reports for MIS must agree with the sample's (libbsdf's
# evaluate functions report that part's density without its cosine; the materials report the
# generated pdf function's). Lit by an emissive quad and a dome, and by a dome alone; the BSDF-only
# reference finds both by its own samples (--environment-sampling bsdf).
set(_prism_mis_density_dir "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures")
set(_prism_mis_density_devices cpu)
if(PRISM_ENABLE_VULKAN)
    list(APPEND _prism_mis_density_devices vulkan)
endif()
if(PRISM_ENABLE_METAL)
    list(APPEND _prism_mis_density_devices metal)
endif()
foreach(_scene IN ITEMS mis_rough_conductor mis_rough_conductor_dome)
    # The files say "metal", which in a test's name means the GPU device.
    string(REPLACE "conductor" "metal" _file "${_scene}")
    set(_args --scene "${_prism_mis_density_dir}/${_file}.usda" --camera /World/Camera --width 64 --height 64
        --adaptive-threshold 0 --seed 0 --no-progress)
    add_test(NAME prism_mis_density_${_scene}_reference
        COMMAND PrismRT ${_args} --spp 1024 --environment-sampling bsdf --device cpu
            --output "${CMAKE_BINARY_DIR}/mis_density/${_scene}_reference.exr")
    set_tests_properties(prism_mis_density_${_scene}_reference PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/mis_density/cache_cpu"
        FIXTURES_SETUP prism_mis_density_${_scene}_reference
        FAIL_REGULAR_EXPRESSION "magenta error material;MDL compile failed")
    foreach(_device IN LISTS _prism_mis_density_devices)
        add_test(NAME prism_mis_density_${_scene}_${_device}_render
            COMMAND PrismRT ${_args} --spp 64 --device ${_device}
                --output "${CMAKE_BINARY_DIR}/mis_density/${_scene}_${_device}.exr")
        set_tests_properties(prism_mis_density_${_scene}_${_device}_render PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/mis_density/cache_${_device}"
            FIXTURES_SETUP prism_mis_density_${_scene}_${_device}
            FAIL_REGULAR_EXPRESSION "magenta error material;MDL compile failed;cannot render the scene on the GPU")
        if(TARGET prism_compare_images)
            add_test(NAME prism_mis_density_${_scene}_${_device}_match
                COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/mis_density/${_scene}_reference.exr"
                    "${CMAKE_BINARY_DIR}/mis_density/${_scene}_${_device}.exr" --tolerance 1 --mean-tolerance 0.01)
            set_tests_properties(prism_mis_density_${_scene}_${_device}_match PROPERTIES
                FIXTURES_REQUIRED "prism_mis_density_${_scene}_reference;prism_mis_density_${_scene}_${_device}")
        endif()
    endforeach()
endforeach()

# Missing materials environment: the MaterialX libraries unset or empty, a directory that
# is not a MaterialX libraries directory, or an MDL SDK that cannot load. Each run names
# what is missing once, writes its image with the magenta error material and exits 1
# (tests/unit/cli/cli_expect_failed_materials.cmake). An environment entry "-NAME" unsets
# NAME (in the script: a test's ENVIRONMENT can only set).
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/empty_materialx_libraries")
set(_prism_env_args "--scene ${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda --width 48 --height 48 --spp 4 --adaptive-threshold 0 --device cpu")
# Windows has no empty environment variables: setting one to "" removes it.
if(WIN32)
    set(_prism_env_empty "is not set")
else()
    set(_prism_env_empty "is empty")
endif()
set(_prism_env_cases
    "no_materialx_libraries|PRISM_MATERIALX_LIBRARY_PATH=+PRISM_MATERIALX_MDL=|the MaterialX libraries were not found: PRISM_MATERIALX_LIBRARY_PATH ${_prism_env_empty}"
    "unset_materialx_libraries|-PRISM_MATERIALX_LIBRARY_PATH+-PRISM_MATERIALX_MDL|the MaterialX libraries were not found: PRISM_MATERIALX_LIBRARY_PATH is not set"
    "empty_materialx_libraries|PRISM_MATERIALX_LIBRARY_PATH=${CMAKE_BINARY_DIR}/empty_materialx_libraries+PRISM_MATERIALX_MDL=|.*is not a MaterialX 'libraries' directory"
    "no_mdl_sdk|PRISM_MDL_SDK_LIBRARY=${CMAKE_BINARY_DIR}/no_such_mdl_sdk_library|the MDL SDK could not be loaded \\([^)]*no_such_mdl_sdk_library: not found\\)")
foreach(_case IN LISTS _prism_env_cases)
    string(REPLACE "|" ";" _parts "${_case}")
    list(GET _parts 0 _name)
    list(GET _parts 1 _entries)
    string(REPLACE "+" ";" _entries "${_entries}")
    list(GET _parts 2 _expect)
    set(_env "")
    set(_unset "")
    foreach(_entry IN LISTS _entries)
        if(_entry MATCHES "^-(.*)$")
            list(APPEND _unset "${CMAKE_MATCH_1}")
        else()
            list(APPEND _env "${_entry}")
        endif()
    endforeach()
    string(REPLACE ";" "," _unset "${_unset}")
    add_test(NAME prism_cli_environment_${_name}
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> "-DARGS=${_prism_env_args}"
            "-DOUTPUT=${CMAKE_BINARY_DIR}/environment_${_name}.exr"
            "-DEXPECT=materials cannot be compiled: ${_expect}" "-DUNSET=${_unset}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_expect_failed_materials.cmake")
    set_tests_properties(prism_cli_environment_${_name} PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/environment_cache;${_env}"
        TIMEOUT 300)
endforeach()

# The Metal device's shader path when the one asked for is missing: each case
# names the cause on stderr. PRISM_METAL_IR_CONVERTER pointing at a missing
# file stands for a machine without Apple's shader converter. Without
# SPIRV-Cross in the build, asking for it falls back to the converter; with
# it, a missing converter falls back to SPIRV-Cross; asking for the converter
# when it cannot load leaves no Metal device and says why. A build without
# the converter path (PRISM_METAL_SHADER_CONVERTER OFF) says so when the
# converter is asked for, and renders on SPIRV-Cross.
if(PRISM_ENABLE_METAL)
    set(_prism_shader_path_args --scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda" --width 16 --height 16
        --spp 1 --adaptive-threshold 0 --denoise none --no-progress --device metal)
    set(_prism_no_converter "PRISM_METAL_IR_CONVERTER=${CMAKE_BINARY_DIR}/no_such_dir/libmetalirconverter.dylib")
    # The messages hold semicolons, which CMake reads as list separators: each
    # case is its own call, and the patterns match the semicolon with ".".
    function(prism_add_metal_shader_path_test name expect)
        add_test(NAME prism_metal_shader_path_${name}
            COMMAND PrismRT ${_prism_shader_path_args} --output "${CMAKE_BINARY_DIR}/metal_shader_path_${name}.exr")
        set_tests_properties(prism_metal_shader_path_${name} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/metal_shader_path_cache;${ARGN}"
            PASS_REGULAR_EXPRESSION "${expect}"
            TIMEOUT 300)
    endfunction()
    if(NOT PRISM_METAL_SHADER_CONVERTER)
        prism_add_metal_shader_path_test(converter_unbuilt
            "this build has no Metal shader converter support. using the SPIRV-Cross path"
            PRISM_METAL_SHADER_PATH=converter)
    else()
        prism_add_metal_shader_path_test(converter_missing
            "Metal shader converter \\(libmetalirconverter\\.dylib\\) could not be loaded"
            "${_prism_no_converter}" PRISM_METAL_SHADER_PATH=converter)
        if(PRISM_METAL_SPIRV_CROSS)
            prism_add_metal_shader_path_test(converter_fallback
                "Metal shader converter not found. using the SPIRV-Cross path" "${_prism_no_converter}")
            # The fallback is the choice of an unset PRISM_METAL_SHADER_PATH: a value in the
            # environment that runs the tests would choose the path itself.
            set_property(TEST prism_metal_shader_path_converter_fallback APPEND PROPERTY
                ENVIRONMENT_MODIFICATION "PRISM_METAL_SHADER_PATH=unset:")
        else()
            prism_add_metal_shader_path_test(spirv_cross_unbuilt
                "PRISM_METAL_SHADER_PATH=spirv-cross, but this build has no SPIRV-Cross. using the Metal shader converter"
                PRISM_METAL_SHADER_PATH=spirv-cross)
        endif()
    endif()
    if(PRISM_METAL_SPIRV_CROSS)
        # Metal's API validation checks the argument buffer against the length
        # the kernel declares, its whole image array included.
        prism_add_metal_shader_path_test(spirv_cross_validation "Rendered 16x16"
            PRISM_METAL_SHADER_PATH=spirv-cross MTL_DEBUG_LAYER=1)
        # The SPIRV-Cross path's math mode through the compile options of
        # systems before macOS 15 (fastMathEnabled; mathMode is macOS 15's),
        # forced with PRISM_METAL_LEGACY_MATH_OPTIONS. Its safe setting
        # (fastMathEnabled off) rounds as no mathMode does: the image agrees
        # with mathMode's safe one to rounding (normalized RMSE 8e-9; fast is
        # bit-identical in both). Each render compiles its own pipelines (its
        # own cache).
        foreach(_options default legacy)
            set(_env "PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/metal_math_options_${_options}_cache"
                PRISM_METAL_SHADER_PATH=spirv-cross)
            set(_expect "Rendered 32x32")
            if(_options STREQUAL "legacy")
                list(APPEND _env PRISM_METAL_LEGACY_MATH_OPTIONS=1)
                set(_expect "setting the math mode through fastMathEnabled, as before macOS 15")
            endif()
            add_test(NAME prism_metal_math_options_${_options}_render
                COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda" --width 32
                    --height 32 --spp 16 --seed 0 --adaptive-threshold 0 --denoise none --no-progress
                    --device metal --output "${CMAKE_BINARY_DIR}/metal_math_options_${_options}.exr")
            set_tests_properties(prism_metal_math_options_${_options}_render PROPERTIES
                ENVIRONMENT "${_prism_test_environment};${_env}"
                PASS_REGULAR_EXPRESSION "${_expect}"
                FIXTURES_SETUP prism_metal_math_options_${_options}
                TIMEOUT 600)
        endforeach()
        if(TARGET prism_compare_images)
            add_test(NAME prism_metal_math_options_match
                COMMAND prism_compare_images "${CMAKE_BINARY_DIR}/metal_math_options_default.exr"
                    "${CMAKE_BINARY_DIR}/metal_math_options_legacy.exr" --tolerance 1e-6 --mean-tolerance 1e-6)
            set_tests_properties(prism_metal_math_options_match PROPERTIES
                FIXTURES_REQUIRED "prism_metal_math_options_default;prism_metal_math_options_legacy")
        endif()
    endif()
endif()
# The release wheels' check (tools/ci/check_dists.py) fails a wheel that holds
# the prism library without that library's licences.
add_test(NAME prism_check_dists_licences_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/check_dists_test.py")
set_tests_properties(prism_check_dists_licences_test PROPERTIES PASS_REGULAR_EXPRESSION "licence check: ok")
# The wheel finds its dependencies' licences at a prefix's top level and in
# share/licenses/<name>/.
add_test(NAME prism_wheel_licences_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/wheel_licenses_test.py")
set_tests_properties(prism_wheel_licences_test PROPERTIES PASS_REGULAR_EXPRESSION "wheel licences: ok")
# A wheel's libraries go to the same folders from one dependency prefix as from several.
add_test(NAME prism_wheel_library_folders_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/wheel_library_folders_test.py")
set_tests_properties(prism_wheel_library_folders_test PROPERTIES PASS_REGULAR_EXPRESSION "wheel library folders: ok")
# The wheel's data files are the repository's without its .gitattributes.
add_test(NAME prism_wheel_resources_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/wheel_resources_test.py")
set_tests_properties(prism_wheel_resources_test PROPERTIES PASS_REGULAR_EXPRESSION "wheel resources: ok")
# The Linux package finds the prefixes' licences in both places too.
add_test(NAME prism_package_licences_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/package_licenses_test.py")
set_tests_properties(prism_package_licences_test PROPERTIES PASS_REGULAR_EXPRESSION "package licences: ok")
# PrismRT Viewer's packages for the three systems (tools/package_viewer.py), made from small made-up packages.
add_test(NAME prism_package_viewer_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/package_viewer_test.py")
set_tests_properties(prism_package_viewer_test PROPERTIES PASS_REGULAR_EXPRESSION "package viewer: ok")
# The zips of the sample scenes (tools/package_samples.py) and their buttons on the website.
add_test(NAME prism_package_samples_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/package_samples_test.py")
set_tests_properties(prism_package_samples_test PROPERTIES PASS_REGULAR_EXPRESSION "package samples: ok")
# The sample scenes (tools/fetch_samples.py).
add_test(NAME prism_fetch_samples_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/fetch_samples_test.py")
set_tests_properties(prism_fetch_samples_test PROPERTIES PASS_REGULAR_EXPRESSION "fetch samples: ok")
# The copies of sample files in assets are the same files; skipped without the fetched scenes.
add_test(NAME prism_kept_samples_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/kept_samples_test.py")
set_tests_properties(prism_kept_samples_test PROPERTIES SKIP_RETURN_CODE 77)
# The disk image of the viewer for macOS (tools/disk_image.py); macOS itself reads one back.
add_test(NAME prism_disk_image_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/disk_image_test.py")
set_tests_properties(prism_disk_image_test PROPERTIES PASS_REGULAR_EXPRESSION "disk image: ok")
# The viewer builds from clones at the commits of tools/deps.json, or from checkouts at these commits.
add_test(NAME prism_viewer_sources_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/viewer_sources_test.py")
set_tests_properties(prism_viewer_sources_test PROPERTIES PASS_REGULAR_EXPRESSION "viewer sources: ok")
# From one merged prefix the packages copy only OpenUSD's own entries of the
# shared lib folder, and only CPython's of the others.
add_test(NAME prism_package_usd_lib_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/package_usd_lib_test.py")
set_tests_properties(prism_package_usd_lib_test PROPERTIES PASS_REGULAR_EXPRESSION "package usd lib: ok")
# The picture check of the packages' programs (tools/check_package_pictures.py): its rules, on made-up pictures.
add_test(NAME prism_package_pictures_test
    COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/package_pictures_test.py")
set_tests_properties(prism_package_pictures_test PROPERTIES PASS_REGULAR_EXPRESSION "package pictures: ok")
# The packages' launchers and the wheels name the compiled Vulkan shaders they carry.
add_test(NAME prism_package_shader_pack_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/package_shader_pack_test.py")
set_tests_properties(prism_package_shader_pack_test PROPERTIES PASS_REGULAR_EXPRESSION "package shader pack: ok")
# The release's assets (tools/ci/release_assets.py): the version first, the
# wheels of each platform in one zip, the checksums of every asset.
add_test(NAME prism_release_assets_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/release_assets_test.py")
set_tests_properties(prism_release_assets_test PROPERTIES PASS_REGULAR_EXPRESSION "release assets: ok")
# How they are attached (tools/ci/attach_release.sh): only a draft release is changed.
add_test(NAME prism_attach_release_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/attach_release_test.py")
set_tests_properties(prism_attach_release_test PROPERTIES
    PASS_REGULAR_EXPRESSION "attach release: ok" SKIP_RETURN_CODE 77)
# Which workflow must have attested each of its files (tools/ci/verify_attestations.sh).
add_test(NAME prism_verify_attestations_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/verify_attestations_test.py")
set_tests_properties(prism_verify_attestations_test PROPERTIES
    PASS_REGULAR_EXPRESSION "verify attestations: ok" SKIP_RETURN_CODE 77)
# The CI's retries (tools/ci/retry.py): the backoff, the step summary, the prefix of a failed attempt.
add_test(NAME prism_ci_retry_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/ci_retry_test.py")
set_tests_properties(prism_ci_retry_test PROPERTIES PASS_REGULAR_EXPRESSION "ci retry: ok")
# The libraries a Linux wheel or package bundles have names of their own: another copy in the process,
# such as a system's libpng, neither replaces them nor is replaced by them.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_program(PRISM_PATCHELF patchelf HINTS ENV PATH)
    add_test(NAME prism_private_libraries_test
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/private_libraries_test.py"
            "${CMAKE_CXX_COMPILER}" "${PRISM_PATCHELF}")
    set_tests_properties(prism_private_libraries_test PROPERTIES SKIP_RETURN_CODE 77)
endif()

# A process exiting with guarded background work pending keeps its exit status.
add_executable(prism_exit_status_test tests/unit/core/exit_status.cpp)
target_link_libraries(prism_exit_status_test PRIVATE PrismRT::core)
add_test(NAME prism_exit_status_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/core/exit_status.py"
        $<TARGET_FILE:prism_exit_status_test>)
# It bounds the time the processes take to exit: alone.
set_tests_properties(prism_exit_status_test PROPERTIES ENVIRONMENT "${_prism_test_environment}" RUN_SERIAL TRUE)

# The frame timeline (src/core/frame_timeline.h): order, picture numbers, threads, exit, clock.
add_executable(prism_frame_timeline_test tests/unit/core/frame_timeline.cpp)
target_link_libraries(prism_frame_timeline_test PRIVATE PrismRT::core)
add_test(NAME prism_frame_timeline_test
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/core/frame_timeline.py"
        $<TARGET_FILE:prism_frame_timeline_test> "${CMAKE_BINARY_DIR}/frame_timeline")
set_tests_properties(prism_frame_timeline_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

# Paths and text as UTF-8, in a process with the code page of the system.
add_executable(prism_utf8_path_test tests/unit/core/utf8_path.cpp)
target_include_directories(prism_utf8_path_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
add_test(NAME prism_utf8_path_test COMMAND prism_utf8_path_test)

# NanoVDB grids from OpenVDB grids, sampled (volume dependencies; PRISM_ENABLE_OPENVDB).
if(PRISM_ENABLE_OPENVDB)
    add_executable(prism_nanovdb_sampling_test tests/unit/volumes/nanovdb_sampling.cpp)
    target_link_libraries(prism_nanovdb_sampling_test PRIVATE prism_openvdb)
    add_test(NAME prism_nanovdb_sampling_test COMMAND prism_nanovdb_sampling_test)
    set_tests_properties(prism_nanovdb_sampling_test PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${PRISM_OPENVDB_RUNTIME};PATH=path_list_prepend:${PRISM_TBB_REDIST}")

    # The shared volume grid lookup (shaders/integrator/volume_grid.h, PNanoVDB) compiled as C++,
    # against NanoVDB's own trilinear sampler.
    add_executable(prism_volume_grid_sampling_test tests/unit/volumes/volume_grid_sampling.cpp)
    target_include_directories(prism_volume_grid_sampling_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/shaders")
    target_link_libraries(prism_volume_grid_sampling_test PRIVATE prism_openvdb)
    add_test(NAME prism_volume_grid_sampling_test COMMAND prism_volume_grid_sampling_test)

    # Delta and ratio tracking (shaders/integrator/volumes.h) against the analytic homogeneous
    # medium, and the majorant grid's bound.
    add_executable(prism_volume_tracking_test tests/unit/volumes/volume_tracking.cpp)
    target_include_directories(prism_volume_tracking_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(prism_volume_tracking_test PRIVATE prism prism_openvdb)
    add_test(NAME prism_volume_tracking_test COMMAND prism_volume_tracking_test)
    set_tests_properties(prism_volume_tracking_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
        TIMEOUT 600)

    # The GPU kernels' volume buffer, its memory check, and the thread ranges of a dispatch.
    add_executable(prism_gpu_volumes_test tests/unit/volumes/gpu_volumes.cpp)
    target_include_directories(prism_gpu_volumes_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(prism_gpu_volumes_test PRIVATE prism prism_openvdb)
    add_test(NAME prism_gpu_volumes_test COMMAND prism_gpu_volumes_test)
    set_tests_properties(prism_gpu_volumes_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

    # OpenVDB files as the scene reads them: inactive and non-finite values, the majorant's bound,
    # grid value types and level sets.
    add_executable(prism_volume_grid_load_test tests/unit/volumes/volume_grid_load.cpp)
    target_include_directories(prism_volume_grid_load_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(prism_volume_grid_load_test PRIVATE prism prism_openvdb)
    add_test(NAME prism_volume_grid_load_test
        COMMAND prism_volume_grid_load_test "${CMAKE_BINARY_DIR}/volume_grid_load")
    set_tests_properties(prism_volume_grid_load_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")

    # MaterialX volume materials as functions of a volume field.
    add_executable(prism_volume_shader_test tests/unit/volumes/volume_shader.cpp)
    target_link_libraries(prism_volume_shader_test PRIVATE prism)
    add_test(NAME prism_volume_shader_test COMMAND prism_volume_shader_test)
    set_tests_properties(prism_volume_shader_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
        SKIP_RETURN_CODE 77)

    # Volumes rendered by the CPU device: an absorbing slab, a white furnace, NEE against phase sampling.
    add_executable(prism_volume_render_test tests/unit/volumes/volume_render.cpp)
    target_link_libraries(prism_volume_render_test PRIVATE PrismRT::core prism)
    add_test(NAME prism_volume_render_test COMMAND prism_volume_render_test)
    set_tests_properties(prism_volume_render_test PROPERTIES ENVIRONMENT "${_prism_test_environment}"
        SKIP_RETURN_CODE 77 TIMEOUT 900)
    if(PRISM_ENABLE_VULKAN)
        add_test(NAME prism_volume_render_materials_vulkan_test COMMAND prism_volume_render_test --device vulkan)
        set_tests_properties(prism_volume_render_materials_vulkan_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77 TIMEOUT 900 LABELS gpu RESOURCE_LOCK gpu)
    endif()
    if(PRISM_ENABLE_METAL)
        target_compile_definitions(prism_volume_render_test PRIVATE PRISM_TEST_METAL=1)
        add_test(NAME prism_volume_render_materials_metal_test COMMAND prism_volume_render_test --device metal)
        set_tests_properties(prism_volume_render_materials_metal_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77 TIMEOUT 900 LABELS gpu RESOURCE_LOCK gpu)
        # Grids that do not fit in the GPU's memory leave the scene to the CPU device: never strict.
        # With no free memory Metal refuses the scene's buffers before it counts the grids.
        add_test(NAME prism_volume_fallback_metal_test COMMAND prism_volume_render_test
            --fallback metal "volume grids need" "out of device memory")
        set_tests_properties(prism_volume_fallback_metal_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_GPU_STRICT=0;PRISM_GPU_FREE_MEMORY_MIB=0"
            SKIP_RETURN_CODE 77 LABELS gpu RESOURCE_LOCK gpu)
    endif()
    add_executable(prism_volume_oracle_test tests/unit/volumes/volume_oracle.cpp)
    target_link_libraries(prism_volume_oracle_test PRIVATE PrismRT::core prism)

    # Analytic volume renders for every device that renders volumes: a slab of linearly varying
    # density, two overlapping chromatic volumes in a white furnace.
    set(_prism_volume_oracle_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_volume_oracle_devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _prism_volume_oracle_devices metal)
    endif()
    foreach(_device IN LISTS _prism_volume_oracle_devices)
        add_test(NAME prism_volume_oracle_${_device}_test COMMAND prism_volume_oracle_test --device ${_device})
        set_tests_properties(prism_volume_oracle_${_device}_test PROPERTIES
            ENVIRONMENT "${_prism_test_environment}" SKIP_RETURN_CODE 77 TIMEOUT 900)
        if(NOT _device STREQUAL "cpu")
            set_tests_properties(prism_volume_oracle_${_device}_test PROPERTIES LABELS gpu RESOURCE_LOCK gpu)
        endif()
    endforeach()

    # The same lookup as HLSL: DXC to SPIR-V with the Vulkan device's options (unoptimized) and
    # with the Metal SPIRV-Cross path's (-O3), and PRISM_PNANOVDB_HLSL (PrismCore.cmake).
    if(PRISM_ENABLE_VULKAN AND PRISM_DXC_EXECUTABLE)
        set(_prism_volume_kernel "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/volumes/volume_grid_kernel.hlsl")
        set(_prism_volume_spirv)
        foreach(_opt O0 O3)
            set(_spv "${CMAKE_BINARY_DIR}/volume_grid_kernel_${_opt}.spv")
            add_custom_command(OUTPUT "${_spv}"
                COMMAND "${PRISM_DXC_EXECUTABLE}" -T cs_6_6 -E main -HV 2021 -spirv -fspv-target-env=vulkan1.3
                    -${_opt} -fspv-max-id 268435455 -I "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
                    -I "${PRISM_PNANOVDB_HLSL}" -Fo "${_spv}" "${_prism_volume_kernel}"
                DEPENDS "${_prism_volume_kernel}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/integrator/volume_grid.h"
                    "${PRISM_PNANOVDB_HLSL}/nanovdb/PNanoVDB.h"
                COMMENT "Compiling the volume grid test kernel (-${_opt})" VERBATIM)
            list(APPEND _prism_volume_spirv "${_spv}")
        endforeach()
        add_custom_target(prism_volume_grid_kernels ALL DEPENDS ${_prism_volume_spirv})

        add_executable(prism_volume_grid_vulkan_test tests/unit/volumes/volume_grid_vulkan.cpp)
        target_include_directories(prism_volume_grid_vulkan_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/shaders")
        target_link_libraries(prism_volume_grid_vulkan_test PRIVATE prism_openvdb Vulkan::Vulkan)
        add_dependencies(prism_volume_grid_vulkan_test prism_volume_grid_kernels)
        # Under the validation layer with GPU-assisted validation where the Vulkan SDK has it.
        set(_prism_volume_vulkan_env)
        if(WIN32 AND DEFINED ENV{VULKAN_SDK} AND EXISTS "$ENV{VULKAN_SDK}/Bin/VkLayer_khronos_validation.json")
            set(_prism_volume_vulkan_env "PRISM_TEST_VALIDATION=1")
        endif()
        add_test(NAME prism_volume_grid_vulkan_test COMMAND prism_volume_grid_vulkan_test ${_prism_volume_spirv})
        set_tests_properties(prism_volume_grid_vulkan_test PROPERTIES ENVIRONMENT "${_prism_volume_vulkan_env}"
            SKIP_RETURN_CODE 77 LABELS gpu RESOURCE_LOCK gpu TIMEOUT 300)

        # SPIRV-Cross translates the optimized kernel to MSL (the Metal device's SPIRV-Cross path;
        # a translation check, no Metal compile).
        find_program(PRISM_SPIRV_CROSS_EXECUTABLE spirv-cross HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
        if(PRISM_SPIRV_CROSS_EXECUTABLE)
            add_test(NAME prism_volume_grid_msl_test
                COMMAND "${PRISM_SPIRV_CROSS_EXECUTABLE}" "${CMAKE_BINARY_DIR}/volume_grid_kernel_O3.spv" --msl
                    --msl-version 30100 --msl-argument-buffers --msl-argument-buffer-tier 1
                    --output "${CMAKE_BINARY_DIR}/volume_grid_kernel.metal")
        endif()
    endif()
endif()
