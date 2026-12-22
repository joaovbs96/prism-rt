# glTF and OBJ scenes in the CLI through the built-in loaders and through OpenUSD's
# file format plugins for them (docs/gltf.md, docs/obj.md): the options and errors
# that both keep (tests/unit/cli/cli_scene_loaders.py), and --strict.
#
# PRISM_USD_FILEFORMATS_ROOT (a cache or environment variable) names the plugins'
# install prefix. Without it only the built-in loaders' tests are registered.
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
            "${_prism_scene_loaders}" ${_loader} ${_check})
    set_tests_properties(${_test} PROPERTIES ENVIRONMENT "${_prism_scene_loader_env}" TIMEOUT 300)
endfunction()

foreach(_check IN ITEMS camera variant light_scale errors)
    prism_add_scene_loader_test(${_check} native)
endforeach()
prism_add_scene_loader_test(fallback native)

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

set(_tests)
foreach(_check IN ITEMS camera variant light_scale errors)
    prism_add_scene_loader_test(${_check} usd)
    list(APPEND _tests prism_cli_scene_loader_${_check}_usd)
endforeach()
# --strict through the plugins, as prism_cli_strict_*: <name>:<scene>:<texts the message has>.
foreach(_case "gltf_texture_missing:strict_gltf_texture_missing.gltf:panel:Image 0"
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
        set(_expect "-DEXPECT_MATERIAL=${_first}" "-DEXPECT_FILE=${_second}")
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
# The plugins join the list the tests already set; bin has the library they share on Windows.
foreach(_test IN LISTS _tests)
    set_property(TEST ${_test} APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PXR_PLUGINPATH_NAME=path_list_append:${_plugins}" "PATH=path_list_prepend:${PRISM_USD_FILEFORMATS_ROOT}/bin")
endforeach()
