# Material AOVs through the CLI and Hydra, and the Hydra material tests
# (loading, MaterialX validation, colour spaces). Included from the
# top-level CMakeLists.txt with PRISM_BUILD_HYDRA.

# --material-aov: EXR layers of USD, glTF and OBJ materials, the colour
# unchanged, template sharing unchanged, failures and strict mode.
if(TARGET prism_material_aovs_usd_test)
    add_test(NAME prism_cli_material_aovs
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
            -DCHECK=$<TARGET_FILE:prism_material_aovs_usd_test>
            "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures"
            "-DSTRICT_DIR=${_prism_strict_dir}" "-DOUTPUT=${CMAKE_BINARY_DIR}/cli_material_aovs"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_material_aovs.cmake")
    set_tests_properties(prism_cli_material_aovs PROPERTIES ENVIRONMENT "${_prism_test_environment}"
        TIMEOUT 600)
endif()
# The same values as Hydra AOVs ("shader:<name>"): equal to the command line's
# layers, unknown values, switches and stops in one session, edits, previews;
# the colour unchanged.
add_executable(prism_hydra_shader_aov_test tests/hydra/shader_aov_test.cpp)
target_include_directories(prism_hydra_shader_aov_test PRIVATE ${PXR_INCLUDE_DIRS})
target_link_libraries(prism_hydra_shader_aov_test PRIVATE usdImagingGL usdShade hd ${PXR_LIBRARIES}
    OpenImageIO::OpenImageIO)
set_target_properties(prism_hydra_shader_aov_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/hydra/plugin>")
add_dependencies(prism_hydra_shader_aov_test hdPrism)
foreach(_device cpu vulkan metal)
    string(TOUPPER ${_device} _backend)
    if(NOT _device STREQUAL "cpu" AND NOT PRISM_ENABLE_${_backend})
        continue()
    endif()
    add_test(NAME prism_hydra_shader_aovs_${_device}
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT> -DTEST=$<TARGET_FILE:prism_hydra_shader_aov_test>
            -DDEVICE=${_device} "-DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/shader_aov_values.usda"
            "-DOUTPUT=${CMAKE_BINARY_DIR}/hydra/shader_aovs_${_device}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/shader_aovs.cmake")
    set_tests_properties(prism_hydra_shader_aovs_${_device} PROPERTIES
        ENVIRONMENT "${_prism_test_environment}" TIMEOUT 600)
    if(_device STREQUAL "cpu")
        set_property(TEST prism_hydra_shader_aovs_cpu APPEND PROPERTY ENVIRONMENT "PRISM_DISABLE_VULKAN=1")
    else()
        set_tests_properties(prism_hydra_shader_aovs_${_device} PROPERTIES LABELS gpu RESOURCE_LOCK gpu)
    endif()
endforeach()
if(TARGET prism_hydra_render)
    add_test(NAME prism_hydra_time_limit
        COMMAND prism_hydra_render "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/parity.usda"
            /World/Camera "${CMAKE_BINARY_DIR}/hydra/time_limit.exr" 32 32 100000000
            --adaptive-threshold 0 --time-limit 2)
    set_tests_properties(prism_hydra_time_limit PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu"
        PASS_REGULAR_EXPRESSION "Render stat timeLimitReached: (1|true)" TIMEOUT 120)
endif()
if(TARGET prism_hydra_render)
    # The direct conversion of material networks (NetworkDocument) against
    # hdMtlx's: PRISM_MATERIAL_CONVERSION=check converts with both and
    # warns where the serialized documents differ. The load profile names
    # each conversion: one left to hdMtlx (hdmtlx_ms) fails the test too.
    foreach(_fixture parity displacement preview_displacement declaration_repairs preview_parity preview_mtlx_parity
                     mtlx_emission mtlx_document_colorspace triplanar_colorspace
                     textured_emitter sss_fallback thin_walled_glass nested_glass_in_water mesh_features)
        add_test(NAME prism_material_conversion_${_fixture}
            COMMAND prism_hydra_render "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/${_fixture}.usda"
                /World/Camera "${CMAKE_BINARY_DIR}/hydra/material_conversion_${_fixture}.exr" 32 32 1
                --adaptive-threshold 0)
        set_tests_properties(prism_material_conversion_${_fixture} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu;PRISM_DISABLE_VULKAN=1;PRISM_MATERIAL_CONVERSION=check;PRISM_LOAD_PROFILE=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/hydra/material_conversion_cache"
            FAIL_REGULAR_EXPRESSION "conversion differs from hdMtlx;hdmtlx_ms=")
    endforeach()
    # Only the command line's networks hold the displacement of the universal context.
    add_test(NAME prism_material_conversion_preview_displacement_cli
        COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures/preview_displacement.usda"
            --camera /World/Camera --width 32 --height 32 --spp 1 --adaptive-threshold 0 --device cpu
            --output "${CMAKE_BINARY_DIR}/hydra/material_conversion_preview_displacement_cli.exr")
    set_tests_properties(prism_material_conversion_preview_displacement_cli PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_MATERIAL_CONVERSION=check;PRISM_LOAD_PROFILE=1;PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/hydra/material_conversion_cache"
        FAIL_REGULAR_EXPRESSION "conversion differs from hdMtlx;hdmtlx_ms=;NodeDef not found")
    # declaration_repairs has a node hdMtlx alone converts (a matrix
    # primvar reader the library does not define).
    set_tests_properties(prism_material_conversion_declaration_repairs PROPERTIES
        FAIL_REGULAR_EXPRESSION "conversion differs from hdMtlx")
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/material_loading_test.cpp")
    add_executable(prism_hydra_material_loading_test
        tests/hydra/material_loading_test.cpp)
    target_link_libraries(prism_hydra_material_loading_test PRIVATE PrismRT::core ${PXR_LIBRARIES})
    add_test(NAME prism_hydra_material_loading_test COMMAND prism_hydra_material_loading_test)
    set_tests_properties(prism_hydra_material_loading_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
endif()
# hdMtlx's validation warning is captured for the material service, the
# document and DocumentLoader's repairs unchanged (hdmtlx_document.h).
add_executable(prism_hdmtlx_validation_test tests/hydra/hdmtlx_validation_test.cpp)
target_link_libraries(prism_hdmtlx_validation_test PRIVATE PrismRT::core ${PXR_LIBRARIES})
add_test(NAME prism_hdmtlx_validation_test COMMAND prism_hdmtlx_validation_test)
set_tests_properties(prism_hdmtlx_validation_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
# Edited material networks convert in the network's order, not in token
# hash order (src/material/materialx/ordered_network_interface.h).
add_executable(prism_ordered_network_interface_test tests/hydra/ordered_network_interface_test.cpp)
target_link_libraries(prism_ordered_network_interface_test PRIVATE PrismRT::core ${PXR_LIBRARIES})
add_test(NAME prism_ordered_network_interface_test COMMAND prism_ordered_network_interface_test)
set_tests_properties(prism_ordered_network_interface_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
# A referenced .mtlx document's colorspace reaches both loaders' material
# networks (src/usd/mtlx_color_space.h; the Hydra side through hdPrismImaging's
# MaterialXConfigAPI adapter, found on PXR_PLUGINPATH_NAME).
add_executable(prism_mtlx_colorspace_test tests/hydra/mtlx_colorspace_test.cpp)
target_link_libraries(prism_mtlx_colorspace_test PRIVATE usdImaging hd ${PXR_LIBRARIES})
target_include_directories(prism_mtlx_colorspace_test PRIVATE ${PXR_INCLUDE_DIRS})
if(MSVC)
    target_compile_options(prism_mtlx_colorspace_test PRIVATE "/Zc:preprocessor")
    # windows.h's COM headers define `interface`, a token Hd's schemas use.
    target_compile_definitions(prism_mtlx_colorspace_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
endif()
add_dependencies(prism_mtlx_colorspace_test hdPrismImaging)
add_test(NAME prism_mtlx_colorspace_test
    COMMAND prism_mtlx_colorspace_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/hydra/fixtures")
set_tests_properties(prism_mtlx_colorspace_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
# UsdImaging's colour-space adapters load from hdPrismImaging, which links only
# OpenUSD: a host that images a stage gets the light's colour-space tags and
# loads neither hdPrism nor the renderer's core.
add_executable(prism_hydra_imaging_adapters_test tests/hydra/imaging_adapters_test.cpp)
target_link_libraries(prism_hydra_imaging_adapters_test PRIVATE usdImaging usdLux usd sdf hd plug tf prism_internal_headers)
target_include_directories(prism_hydra_imaging_adapters_test PRIVATE ${PXR_INCLUDE_DIRS})
if(MSVC)
    target_compile_options(prism_hydra_imaging_adapters_test PRIVATE "/Zc:preprocessor")
endif()
add_dependencies(prism_hydra_imaging_adapters_test hdPrismImaging)
add_test(NAME prism_hydra_imaging_adapters_test COMMAND prism_hydra_imaging_adapters_test)
set_tests_properties(prism_hydra_imaging_adapters_test PROPERTIES ENVIRONMENT "${_prism_test_environment}")
