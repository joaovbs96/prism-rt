# Tests of the pbrt-v4 and Mitsuba 3 scene plugins (docs/scene_plugins.md).
#
# The plugins are OpenUSD file format plugins built by tools/build_scene_plugins.py
# (or tools/build_scene_plugins.ps1).
# A fixture is registered only when its plugin is installed: PRISM_USD_PBRT_ROOT
# and PRISM_USD_MITSUBA_ROOT (cache variables, or environment variables of the same
# name) name the install prefixes. Without them nothing here is registered.
#
# Per plugin: the CLI-vs-Hydra parity fixture, and a stability check that renders
# the scene twice with the CLI (CPU, fixed samples, no adaptive sampling, one seed)
# and compares the two images exactly.
if(NOT TARGET prism_hydra_render OR NOT TARGET prism_compare_images)
    return()
endif()
if(CMAKE_VERSION VERSION_LESS 3.22)
    message(STATUS "PrismRT: scene plugin tests need CMake 3.22 (ENVIRONMENT_MODIFICATION); skipped")
    return()
endif()

# prism_add_scene_plugin_tests(<name> <variable> <plugin folder> <scene> <camera>)
function(prism_add_scene_plugin_tests _name _variable _folder _scene _camera)
    set(_prefix "${${_variable}}")
    if(NOT _prefix AND DEFINED ENV{${_variable}})
        set(_prefix "$ENV{${_variable}}")
    endif()
    set(_resources "${_prefix}/plugin/usd/${_folder}/resources")
    # Whether the tests are registered, for tools/run_ci_tests.py: CI runs them.
    string(TOUPPER "${_name}" _upper)
    if(NOT _prefix OR NOT EXISTS "${_resources}/plugInfo.json")
        message(STATUS "PrismRT: ${_variable} not set or without the plugin; no ${_name} scene tests")
        set(PRISM_SCENE_PLUGIN_TESTS_${_upper} OFF CACHE INTERNAL "${_name} scene plugin tests registered")
        return()
    endif()
    message(STATUS "PrismRT: ${_name} scene tests with ${_resources}")
    set(PRISM_SCENE_PLUGIN_TESTS_${_upper} ON CACHE INTERNAL "${_name} scene plugin tests registered")

    set(_tests)
    prism_add_parity_fixture(NAME scene_plugin_${_name} SCENE "${_scene}" CAMERA ${_camera}
        WIDTH 64 HEIGHT 64 SPP 32 TOLERANCE 0.05 MEAN_TOLERANCE 0.02
        ENVIRONMENT_MODIFICATION "PXR_PLUGINPATH_NAME=path_list_append:${_resources}")
    list(APPEND _tests prism_parity_scene_plugin_${_name}_match)

    set(_dir "${CMAKE_BINARY_DIR}/scene_plugins/${_name}")
    foreach(_run IN ITEMS first second)
        add_test(NAME prism_scene_plugin_${_name}_${_run}
            COMMAND PrismRT --scene "${CMAKE_CURRENT_SOURCE_DIR}/${_scene}" --camera ${_camera}
                --width 64 --height 64 --spp 32 --device cpu ${_prism_fixed_sampling} --seed 0
                --output "${_dir}/${_run}.exr")
        set_tests_properties(prism_scene_plugin_${_name}_${_run} PROPERTIES
            ENVIRONMENT "${_prism_test_environment};PRISM_DEVICE=cpu;PRISM_CACHE_DIR=${_dir}/cache"
            ENVIRONMENT_MODIFICATION "PXR_PLUGINPATH_NAME=path_list_append:${_resources}"
            FIXTURES_SETUP prism_scene_plugin_${_name})
    endforeach()
    add_test(NAME prism_scene_plugin_${_name}_stable
        COMMAND prism_compare_images "${_dir}/first.exr" "${_dir}/second.exr" --exact)
    set_tests_properties(prism_scene_plugin_${_name}_stable PROPERTIES
        FIXTURES_REQUIRED prism_scene_plugin_${_name})

    # The plugin folder joins the list the parity test already set (the Hydra delegate's).
    foreach(_test IN LISTS _tests)
        set_property(TEST ${_test} APPEND PROPERTY ENVIRONMENT_MODIFICATION
            "PXR_PLUGINPATH_NAME=path_list_append:${_resources}")
    endforeach()
endfunction()

prism_add_scene_plugin_tests(pbrt PRISM_USD_PBRT_ROOT usdPbrt
    tests/hydra/fixtures/scene_plugins/small.pbrt /Scene/Cameras/Camera)
prism_add_scene_plugin_tests(mitsuba PRISM_USD_MITSUBA_ROOT usdMitsuba
    tests/hydra/fixtures/scene_plugins/small_mitsuba.xml /Scene/Cameras/Main)
