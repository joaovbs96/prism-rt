# glTF and OBJ scenes in the CLI through the built-in loaders and through OpenUSD's file format
# plugins, whose install prefix is PRISM_USD_FILEFORMATS_ROOT (a cache or environment variable).
# Without it only the built-in loaders' tests are registered. PRISM_SCENE_PLUGIN_TESTS_FILEFORMATS
# in the cache says whether the plugins' tests are: ON or OFF.
set(PRISM_SCENE_PLUGIN_TESTS_FILEFORMATS OFF CACHE INTERNAL "The glTF and OBJ plugin tests are registered")
if(NOT PRISM_BUILD_HYDRA OR NOT TARGET prism_compare_images OR NOT Python3_EXECUTABLE)
    return()
endif()

set(_prism_scene_loaders "${CMAKE_BINARY_DIR}/scene_loaders")
set(_prism_scene_loader_env ${_prism_test_environment} "PRISM_CACHE_DIR=${_prism_scene_loaders}/cache")

function(prism_add_scene_loader_test _check _loader)
    set(_test prism_cli_scene_loader_${_check}_${_loader})
    add_test(NAME ${_test}
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_scene_loaders.py"
            $<TARGET_FILE:PrismRT> $<TARGET_FILE:prism_compare_images> "${CMAKE_CURRENT_SOURCE_DIR}/tests"
            "${_prism_scene_loaders}" ${_loader} ${_check} ${ARGN})
    set_tests_properties(${_test} PROPERTIES ENVIRONMENT "${_prism_scene_loader_env}" TIMEOUT 300)
endfunction()

foreach(_check IN ITEMS camera variant light_scale errors upper_case)
    prism_add_scene_loader_test(${_check} native)
endforeach()
foreach(_check IN ITEMS fallback broken)
    prism_add_scene_loader_test(${_check} native)
    set_tests_properties(prism_cli_scene_loader_${_check}_native PROPERTIES SKIP_RETURN_CODE 77)
endforeach()
# prism::gltf::Load and prism::obj::Load: a program with prism/usd.h, and one without OpenUSD.
add_executable(prism_scene_file_loader_test tests/unit/loaders/scene_file_loader.cpp)
target_link_libraries(prism_scene_file_loader_test PRIVATE PrismRT::core)
target_compile_definitions(prism_scene_file_loader_test PRIVATE PRISM_TEST_WITH_USD=1)
add_executable(prism_scene_file_loader_core_test tests/unit/loaders/scene_file_loader.cpp)
target_link_libraries(prism_scene_file_loader_core_test PRIVATE prism_gltf prism_obj prism)
foreach(_test IN ITEMS scene_file_loader scene_file_loader_core)
    add_test(NAME prism_${_test}_native
        COMMAND prism_${_test}_test "${CMAKE_CURRENT_SOURCE_DIR}/tests" native)
    set_tests_properties(prism_${_test}_native PROPERTIES ENVIRONMENT "${_prism_scene_loader_env}"
        SKIP_RETURN_CODE 77)
endforeach()
# Tests of the built-in loaders' own messages and programs, also with the plugins in the environment.
foreach(_test IN ITEMS gltf_ktx2_png_cpu_render gltf_ktx2_basisu_cpu_render gltf_ktx2_only_cpu_render
        gltf_ktx2_only_unsupported_render gltf_error_material_render obj_displaced_render
        obj_malformed_indices_render cli_strict_gltf_texture_missing cli_strict_gltf_texture_without_image
        cli_strict_obj_texture_missing shared_programs_obj_pbr shared_programs_gltf_spheres)
    if(TEST prism_${_test})
        set_property(TEST prism_${_test} APPEND PROPERTY ENVIRONMENT PRISM_SCENE_LOADER=native)
    endif()
endforeach()

set(_plugins "${PRISM_USD_FILEFORMATS_ROOT}/plugin/usd")
if(NOT PRISM_USD_FILEFORMATS_ROOT OR NOT EXISTS "${_plugins}/usdGltf/resources/plugInfo.json"
        OR NOT EXISTS "${_plugins}/usdObj/resources/plugInfo.json")
    message(STATUS "PrismRT: PRISM_USD_FILEFORMATS_ROOT not set or without the plugins; no glTF and OBJ plugin tests")
    return()
endif()
if(CMAKE_VERSION VERSION_LESS 3.22)
    message(STATUS "PrismRT: glTF and OBJ plugin tests need CMake 3.22 (ENVIRONMENT_MODIFICATION); skipped")
    return()
endif()
message(STATUS "PrismRT: glTF and OBJ plugin tests with ${_plugins}")

# Adds the plugins to the environment the tests already set (also PrismPython.cmake's); bin has
# the library they share on Windows.
function(prism_add_scene_plugins_to_tests)
    foreach(_test IN LISTS ARGN)
        set_property(TEST ${_test} APPEND PROPERTY ENVIRONMENT_MODIFICATION
            "PXR_PLUGINPATH_NAME=path_list_append:${PRISM_USD_FILEFORMATS_ROOT}/plugin/usd"
            "PATH=path_list_prepend:${PRISM_USD_FILEFORMATS_ROOT}/bin")
    endforeach()
endfunction()

set(_tests)
foreach(_check IN ITEMS camera variant light_scale errors images malformed upper_case default
        # The cases of tests/unit/cli/scene_loader_files.py.
        file_gltf_webp file_gltf_upper_case_image file_gltf_interleaved file_obj_tga file_obj_bmp
        file_obj_same_names file_obj_library_folder file_obj_two_libraries file_obj_tabs
        file_obj_tab_after_keyword file_obj_indented file_obj_one_texture_coordinate
        file_obj_gray_specular file_obj_map_scale)
    prism_add_scene_loader_test(${_check} usd)
    list(APPEND _tests prism_cli_scene_loader_${_check}_usd)
endforeach()
if(TARGET prism_hydra_render)
    foreach(_check IN ITEMS hydra skipped_files)
        prism_add_scene_loader_test(${_check} usd $<TARGET_FILE:prism_hydra_render>)
        list(APPEND _tests prism_cli_scene_loader_${_check}_usd)
    endforeach()
endif()
add_test(NAME prism_scene_file_loader_usd
    COMMAND prism_scene_file_loader_test "${CMAKE_CURRENT_SOURCE_DIR}/tests" usd)
add_test(NAME prism_scene_file_loader_core_with_plugins
    COMMAND prism_scene_file_loader_core_test "${CMAKE_CURRENT_SOURCE_DIR}/tests" native)
set_tests_properties(prism_scene_file_loader_usd prism_scene_file_loader_core_with_plugins PROPERTIES
    ENVIRONMENT "${_prism_scene_loader_env}")
list(APPEND _tests prism_scene_file_loader_usd prism_scene_file_loader_core_with_plugins)
# A material that fails to compile, as prism_gltf_error_material_render.
add_test(NAME prism_cli_plugin_error_material_render
    COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
        "-DARGS=--scene ${CMAKE_CURRENT_SOURCE_DIR}/tests/gltf/metal_rough_spheres.gltf --camera-position 0,0,12 --camera-target 0,0,0 --vfov 30 --width 48 --height 24 --spp 4 --adaptive-threshold 0 --device cpu --working-space lin_rec709 --env-color 0,0,0"
        "-DOUTPUT=${_prism_scene_loaders}/error_material.exr" "-DEXPECT=magenta"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_expect_failed_materials.cmake")
set_tests_properties(prism_cli_plugin_error_material_render PROPERTIES
    ENVIRONMENT "${_prism_scene_loader_env};PRISM_SCENE_LOADER=usd;PRISM_MATERIALX_LIBRARY_PATH="
    FIXTURES_SETUP prism_cli_plugin_error_material TIMEOUT 300)
list(APPEND _tests prism_cli_plugin_error_material_render)
add_test(NAME prism_cli_plugin_error_material_test
    COMMAND prism_gltf_material_test --check-error-material "${_prism_scene_loaders}/error_material.exr")
set_tests_properties(prism_cli_plugin_error_material_test PROPERTIES
    FIXTURES_REQUIRED prism_cli_plugin_error_material)
# --strict through the plugins, as prism_cli_strict_*: <name>:<scene>:<texts the message has>.
foreach(_case "gltf_texture_missing:strict_gltf_texture_missing.gltf:panel:Image 0"
              "gltf_texture_without_image:strict_gltf_texture_without_image.gltf:panel:texture 0"
              "obj_texture_missing:strict_obj_texture_missing.obj:textures/missing.png:is missing and ignored"
              "gltf_ok:strict_gltf_ok.gltf::" "obj_ok:strict_obj_ok.obj::")
    string(REPLACE ":" ";" _parts "${_case}")
    list(GET _parts 0 _name)
    list(GET _parts 1 _scene)
    list(GET _parts 2 _first)
    list(GET _parts 3 _second)
    if(_first STREQUAL "")
        set(_expect -DEXPECT_OK=1 -DCOMPARE=$<TARGET_FILE:prism_compare_images>)
    else()
        set(_expect "-DEXPECT_MATERIAL=${_first}" "-DEXPECT_FILE=${_second}"
            "-DEXPECT_PROBLEMS=problems? in the file")
    endif()
    add_test(NAME prism_cli_plugin_strict_${_name}
        COMMAND ${CMAKE_COMMAND} -DPRISMRT=$<TARGET_FILE:PrismRT>
            "-DSCENE=${CMAKE_CURRENT_SOURCE_DIR}/tests/strict/${_scene}"
            "-DCAMERA=--camera-position 0,0,4 --camera-target 0,0,0 --env-color 1,1,1"
            "-DOUTPUT=${_prism_scene_loaders}/strict_${_name}" ${_expect}
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cli/cli_strict.cmake")
    set_tests_properties(prism_cli_plugin_strict_${_name} PROPERTIES
        ENVIRONMENT "${_prism_scene_loader_env};PRISM_SCENE_LOADER=usd" TIMEOUT 300)
    list(APPEND _tests prism_cli_plugin_strict_${_name})
endforeach()
prism_add_scene_plugins_to_tests(${_tests})
set(PRISM_SCENE_PLUGIN_TESTS_FILEFORMATS ON CACHE INTERNAL "The glTF and OBJ plugin tests are registered")
