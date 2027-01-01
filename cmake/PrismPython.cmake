# The Python package prismrt (docs/python.md): the nanobind extension
# modules prismrt._prism (the core with glTF, OBJ and image writing) and
# prismrt._prism_usd (prism_usd), linked to the shared prism.dll and
# prism_usd.dll (never a second copy of the core), the pure-Python package
# from python/prismrt, generated .pyi stubs, and pytest tests under CTest.
#
# The build tree's package is ${CMAKE_BINARY_DIR}/python/prismrt; put
# ${CMAKE_BINARY_DIR}/python on PYTHONPATH. _build_config.py there names the
# directories of prism.dll and its dependencies (os.add_dll_directory) and
# the MaterialX/MDL defaults, so no PATH setup is needed.
#
# nanobind comes from tools/deps.json's version: nanobind_DIR (its cmake
# directory, e.g. a `pip install --target <prefix> nanobind==<version>`),
# else `python -m nanobind --cmake_dir`. PRISM_BUILD_PYTHON defaults to ON
# when nanobind is found.

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/tools/deps.json" _prism_python_deps)
string(JSON PRISM_NANOBIND_VERSION GET "${_prism_python_deps}" nanobind version)

if(NOT nanobind_DIR AND Python3_EXECUTABLE)
    execute_process(COMMAND "${Python3_EXECUTABLE}" -m nanobind --cmake_dir
        OUTPUT_VARIABLE _prism_nanobind_dir OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _prism_nanobind_result ERROR_QUIET)
    if(_prism_nanobind_result EQUAL 0 AND EXISTS "${_prism_nanobind_dir}")
        set(nanobind_DIR "${_prism_nanobind_dir}" CACHE PATH "nanobind's CMake package directory")
    endif()
endif()
# nanobind's CMake functions use FindPython's Python_* names: the same
# interpreter as the rest of the build (Python3_*). Python 3.12 or later, for
# the stable ABI (Development.SABIModule: the limited API's library).
if(nanobind_DIR AND NOT TARGET Python::Module)
    set(Python_EXECUTABLE "${Python3_EXECUTABLE}")
    find_package(Python 3.12 COMPONENTS Interpreter Development.Module Development.SABIModule QUIET)
    # As for Python3::Python (CMakeLists.txt): every configuration of the
    # Visual Studio generators links the one Python library.
    if(WIN32 AND TARGET Python::Module)
        foreach(_config DEBUG RELEASE MINSIZEREL RELWITHDEBINFO)
            set_property(TARGET Python::Module PROPERTY IMPORTED_IMPLIB_${_config} "${Python3_LIBRARY_RELEASE}")
        endforeach()
    endif()
    # The same for the stable ABI's python3.lib, which the modules link.
    if(WIN32 AND TARGET Python::SABIModule AND Python_SABI_LIBRARY_RELEASE)
        foreach(_config DEBUG RELEASE MINSIZEREL RELWITHDEBINFO)
            set_property(TARGET Python::SABIModule PROPERTY IMPORTED_IMPLIB_${_config} "${Python_SABI_LIBRARY_RELEASE}")
        endforeach()
    endif()
endif()
if(nanobind_DIR AND TARGET Python::Module)
    find_package(nanobind CONFIG QUIET)
endif()
if(nanobind_FOUND)
    set(_prism_python_default ON)
else()
    set(_prism_python_default OFF)
endif()
option(PRISM_BUILD_PYTHON "Build the Python package prismrt (nanobind; default: ON when nanobind is found)"
    ${_prism_python_default})
if(NOT PRISM_BUILD_PYTHON)
    if(nanobind_FOUND)
        message(STATUS "PrismRT: Python bindings off (PRISM_BUILD_PYTHON=OFF)")
    elseif(nanobind_DIR)
        message(STATUS "PrismRT: Python bindings off (they need Python 3.12 or later with "
            "Development.SABIModule; found ${Python3_VERSION})")
    else()
        message(STATUS "PrismRT: Python bindings off (nanobind not found; docs/python.md)")
    endif()
    return()
endif()
if(NOT nanobind_FOUND)
    message(FATAL_ERROR "PRISM_BUILD_PYTHON needs nanobind ${PRISM_NANOBIND_VERSION} (set nanobind_DIR; "
        "docs/python.md) and Python 3.12 or later with its Development.Module and Development.SABIModule components")
endif()
# nanobind builds the full-ABI module silently when the stable ABI is not
# available: the wheel scripts (tools/build_wheel.py) then refuse it.
if(NOT TARGET Python::SABIModule)
    message(FATAL_ERROR "PRISM_BUILD_PYTHON needs Python's Development.SABIModule component (the stable ABI)")
endif()
prism_require_minimum_version(NANOBIND nanobind "${nanobind_VERSION}")
if(NOT nanobind_VERSION VERSION_EQUAL PRISM_NANOBIND_VERSION)
    message(WARNING "PrismRT: nanobind ${nanobind_VERSION}, tools/deps.json says ${PRISM_NANOBIND_VERSION}")
endif()
message(STATUS "PrismRT: nanobind ${nanobind_VERSION} (Python ${Python_VERSION})")

set(PRISM_PYTHON_PACKAGE_DIR "${CMAKE_BINARY_DIR}/python/prismrt")
file(GLOB PRISM_PYTHON_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/python/prismrt/*.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/python/prismrt/py.typed")

# The stable ABI (Python 3.12 and later): one build of the modules for every
# later CPython (the cp312-abi3 wheel).
nanobind_add_module(_prism STABLE_ABI NB_STATIC "${CMAKE_CURRENT_SOURCE_DIR}/python/src/module.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/python/src/bind_types.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/python/src/bind_scene.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/python/src/bind_session.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/python/src/bind_renderer.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/python/src/bind_io.cpp")
# glTF and OBJ first (the tinyobjloader link-order note in cmake/PrismModules.cmake).
target_link_libraries(_prism PRIVATE prism_gltf prism_obj prism prism_io)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(_prism PRIVATE TBB::tbb)  # KeepTbbUntilProcessEnd (module.cpp)
endif()
# OpenUSD's headers include boost.python, which needs the full Python API: the
# pxr code is a static library without Py_LIMITED_API (python/src/usd_stage.h)
# that makes no Python calls of its own, and the module includes no pxr header.
add_library(prism_python_usd_stage STATIC "${CMAKE_CURRENT_SOURCE_DIR}/python/src/usd_stage.cpp")
target_link_libraries(prism_python_usd_stage PRIVATE prism prism_usd)
target_include_directories(prism_python_usd_stage PRIVATE ${Python_INCLUDE_DIRS})
set_target_properties(prism_python_usd_stage PROPERTIES POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
nanobind_add_module(_prism_usd STABLE_ABI NB_STATIC "${CMAKE_CURRENT_SOURCE_DIR}/python/src/usd_module.cpp")
target_link_libraries(_prism_usd PRIVATE prism_python_usd_stage prism prism_usd prism_cli)
# The `prismrt` command runs the command-line program (src/cli/cli_program.h).
target_include_directories(_prism_usd PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/cli")
# As prism_usd: only the OpenUSD libraries it uses (PrismModules.cmake).
if(APPLE)
    target_link_options(_prism_usd PRIVATE "LINKER:-dead_strip_dylibs")
elseif(UNIX)
    target_link_options(_prism_usd PRIVATE "LINKER:--as-needed")
endif()
if(WIN32)
    target_link_libraries(_prism_usd PRIVATE psapi)
endif()
foreach(_prism_python_module IN ITEMS _prism _prism_usd)
    target_include_directories(${_prism_python_module} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/python/src")
    set_target_properties(${_prism_python_module} PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${PRISM_PYTHON_PACKAGE_DIR}"
        RUNTIME_OUTPUT_DIRECTORY "${PRISM_PYTHON_PACKAGE_DIR}")
    foreach(_config IN ITEMS DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
        set_target_properties(${_prism_python_module} PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY_${_config} "${PRISM_PYTHON_PACKAGE_DIR}"
            RUNTIME_OUTPUT_DIRECTORY_${_config} "${PRISM_PYTHON_PACKAGE_DIR}")
    endforeach()
endforeach()

# The Python of the Windows package's launchers (tools/package/*.bat).
if(WIN32)
    add_executable(prism_python "${CMAKE_CURRENT_SOURCE_DIR}/tools/package/prism_python.cpp")
    target_link_libraries(prism_python PRIVATE Python::SABIModule)
    prism_enable_long_paths(prism_python)
    set_target_properties(prism_python PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/python>")
endif()

# The pure-Python package beside the extensions.
set(_prism_python_copied "")
foreach(_source IN LISTS PRISM_PYTHON_SOURCES)
    get_filename_component(_name "${_source}" NAME)
    add_custom_command(OUTPUT "${PRISM_PYTHON_PACKAGE_DIR}/${_name}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_source}" "${PRISM_PYTHON_PACKAGE_DIR}/${_name}"
        DEPENDS "${_source}" COMMENT "prismrt: ${_name}")
    list(APPEND _prism_python_copied "${PRISM_PYTHON_PACKAGE_DIR}/${_name}")
endforeach()

# The build tree's DLL directories and environment defaults (prismrt/_dll.py). The glTF and OBJ
# plugins' bin is one: built with --for-wheel, they don't search PATH for the library they link.
set(_prism_python_dll_dirs "$<TARGET_FILE_DIR:prism>" "$<TARGET_FILE_DIR:prism_usd>" "$<TARGET_FILE_DIR:usd>")
foreach(_dir IN ITEMS "${PRISM_IMAGE_DEPS_BIN}" "${PRISM_TBB_REDIST}" "${PRISM_EMBREE_RUNTIME_DIR}"
        "${PRISM_EMBREE_BUILD_RUNTIME}" "${PRISM_OIDN_RUNTIME}" "${PRISM_OPENVDB_RUNTIME}" "${MDL_SDK_DIR}/bin"
        "${MDL_SDK_DIR}/nt-x86-64/lib"
        "${PRISM_USD_ROOT}/bin" "${PRISM_USD_ROOT}/lib" "${PRISM_OPENSUBDIV_ROOT}/bin"
        "${PRISM_MATERIALX_ROOT}/bin" "${PRISM_MATERIALX_ROOT}/lib" "${PRISM_USD_FILEFORMATS_ROOT}/bin")
    if(_dir AND EXISTS "${_dir}" AND NOT _dir MATCHES "^/")
        list(APPEND _prism_python_dll_dirs "${_dir}")
    endif()
endforeach()
set(_prism_python_dll_list "")
foreach(_dir IN LISTS _prism_python_dll_dirs)
    string(APPEND _prism_python_dll_list "    r\"${_dir}\",\n")
endforeach()
# The MSVC runtime prism.dll needs: 14.<compiler minor> (19.4x <-> 14.4x).
set(_prism_msvc_runtime "None")
if(MSVC AND CMAKE_CXX_COMPILER_VERSION MATCHES "^19\\.([0-9]+)")
    set(_prism_msvc_runtime "(14, ${CMAKE_MATCH_1})")
endif()
# Per configuration (the DLL directories are), copied into the package by
# the configuration that builds it.
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/python_config/$<CONFIG>/_build_config.py" CONTENT
"# Generated by cmake/PrismPython.cmake for this build tree (not packaged).
DLL_DIRECTORIES = [
${_prism_python_dll_list}]
ENVIRONMENT = {
    \"PRISM_MATERIALX_LIBRARY_PATH\": r\"${PRISM_MATERIALX_LIBRARY_PATH}\",
    \"PXR_MTLX_STDLIB_SEARCH_PATHS\": r\"${PRISM_MATERIALX_LIBRARY_PATH}\",
    \"PRISM_MATERIALX_MDL\": r\"${PRISM_MATERIALX_MDL}\",
    \"MDL_SDK_ROOT\": r\"${MDL_SDK_DIR}\",
}
VERSION = \"${PRISM_VERSION_STRING}\"
USD_VERSION = (${PXR_MAJOR_VERSION}, ${PXR_MINOR_VERSION}, ${PXR_PATCH_VERSION})
USD_LIBRARY = r\"$<TARGET_FILE:usd>\"
MSVC_RUNTIME_MINIMUM = ${_prism_msvc_runtime}
")
add_custom_command(TARGET _prism POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_BINARY_DIR}/python_config/$<CONFIG>/_build_config.py"
        "${PRISM_PYTHON_PACKAGE_DIR}/_build_config.py"
    COMMENT "prismrt: _build_config.py")

# Stubs (nanobind's stubgen imports the built module through the package).
# The command nanobind_add_stub would add, run through `cmake -E env` so that
# the import sees a cache folder inside the build tree (per configuration),
# never the user's: nanobind_add_stub has no way to set the environment.
# `cmake -E env NAME=value <command>` is the same on every generator (Ninja,
# Makefiles, Visual Studio, Xcode) and needs no shell syntax.
if(EXISTS "${NB_DIR}/src/stubgen.py")
    set(_prism_stubgen "${NB_DIR}/src/stubgen.py")
elseif(EXISTS "${NB_DIR}/stubgen.py")
    set(_prism_stubgen "${NB_DIR}/stubgen.py")
else()
    message(FATAL_ERROR "nanobind's stubgen.py is not in '${NB_DIR}'")
endif()
set(_prism_stub_python_path "${CMAKE_BINARY_DIR}/python")
function(prism_add_stub name module output)
    add_custom_command(OUTPUT "${output}"
        COMMAND ${CMAKE_COMMAND} -E env "PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/build_cache/$<CONFIG>"
            "${Python_EXECUTABLE}" "${_prism_stubgen}" -q -i "${_prism_stub_python_path}" -m "${module}"
            -o "${output}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
        DEPENDS ${ARGN} "${_prism_stubgen}"
        COMMENT "prismrt: ${module} stubs"
        VERBATIM)
    add_custom_target(${name} ALL DEPENDS "${output}")
endfunction()
prism_add_stub(_prism_stub prismrt._prism "${PRISM_PYTHON_PACKAGE_DIR}/_prism.pyi" _prism ${_prism_python_copied})
prism_add_stub(_prism_usd_stub prismrt._prism_usd "${PRISM_PYTHON_PACKAGE_DIR}/_prism_usd.pyi"
    _prism_usd _prism_stub ${_prism_python_copied})
add_custom_target(prismrt_python ALL DEPENDS ${_prism_python_copied} _prism _prism_usd _prism_stub _prism_usd_stub)

# Tests: pytest under CTest (label python; the Vulkan test also gpu). They
# need pytest and NumPy in this Python (docs/python.md). PYTHONFAULTHANDLER
# prints the Python stack on a crash from the interpreter's start, so also
# while conftest.py imports the package (before pytest's own handler) and in
# the Python child processes the tests start.
if(PRISM_BUILD_HYDRA)
    set(_prism_python_test_env ${_prism_test_environment}
        "PYTHONFAULTHANDLER=1"
        "PRISM_TEST_PACKAGE=${CMAKE_BINARY_DIR}/python"
        "PRISM_TEST_PXR=${PRISM_USD_ROOT}/lib/python"
        "PRISM_TEST_CLI=$<TARGET_FILE:PrismRT>"
        "PRISM_TEST_COMPARE=$<TARGET_FILE:prism_compare_images>"
        "PRISM_TEST_HYDRA_RENDER=$<TARGET_FILE:prism_hydra_render>"
        "PRISM_TEST_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}"
        "PRISM_TEST_VERSION=${PRISM_VERSION_STRING}"
        "PRISM_TEST_OUTPUT=${CMAKE_BINARY_DIR}/python_tests")
    foreach(_prism_python_test IN ITEMS api volume defaults camera_errors version denoise_hint render progress exit usd preview backdrop motion instance_edits images output_attributes material_aovs uv_layout caustic caustic_settings pixel_filter exr_metadata cache_policy render_settings texture_size_limit cli_equivalents scene_files curves non_ascii_folder platform self_test vulkan)
        set(_name prism_python_${_prism_python_test})
        if(_prism_python_test STREQUAL "vulkan")
            if(NOT PRISM_ENABLE_VULKAN)
                continue()
            endif()
            set(_name prism_python_render_vulkan)
        endif()
        add_test(NAME ${_name}
            COMMAND "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider -rs
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/python/test_${_prism_python_test}.py")
        set(_env ${_prism_python_test_env})
        if(NOT _prism_python_test STREQUAL "vulkan")
            list(APPEND _env "PRISM_DISABLE_VULKAN=1")  # CPU tests open no GPU device
        endif()
        if(_prism_python_test MATCHES "^(backdrop|cli_equivalents|scene_files)$")
            list(APPEND _env "PRISM_SCENE_LOADER=native")
        endif()
        if(_prism_python_test STREQUAL "defaults")
            list(APPEND _env "PRISM_PIXEL_FILTER=")
        endif()
        set_tests_properties(${_name} PROPERTIES ENVIRONMENT "${_env}" LABELS python
            TIMEOUT 600 SKIP_REGULAR_EXPRESSION "[0-9]+ skipped, 0 passed|^[0-9]+ skipped in")
    endforeach()
    # A stand-in for libtcm.so.1, which oneTBB opens where a system has it.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_library(prism_test_slow_exit_tcm SHARED "${CMAKE_CURRENT_SOURCE_DIR}/tests/python/slow_exit_tcm.cpp")
        set_target_properties(prism_test_slow_exit_tcm PROPERTIES
            OUTPUT_NAME tcm SUFFIX ".so.1" LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/python_test_tcm/$<CONFIG>")
        set_property(TEST prism_python_exit APPEND PROPERTY
            ENVIRONMENT "PRISM_TEST_SLOW_EXIT_TCM=$<TARGET_FILE:prism_test_slow_exit_tcm>"
            "PRISM_TEST_TBB_VERSION=${TBB_VERSION}")
    endif()
    # Many CPU samples: room for a machine that runs other work.
    set_tests_properties(prism_python_caustic_settings PROPERTIES TIMEOUT 1200)
    # A scene that does not fit in the GPU's memory (test hooks). The CPU
    # fallback is part of it, so strict mode is off.
    foreach(_prism_memory_device IN ITEMS vulkan metal)
        string(TOUPPER "PRISM_ENABLE_${_prism_memory_device}" _prism_memory_enabled)
        if(NOT ${_prism_memory_enabled})
            continue()
        endif()
        add_test(NAME prism_python_gpu_memory_${_prism_memory_device}
            COMMAND "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider -rs
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/python/test_gpu_memory.py")
        set_tests_properties(prism_python_gpu_memory_${_prism_memory_device} PROPERTIES
            ENVIRONMENT "${_prism_python_test_env};PRISM_TEST_GPU_DEVICE=${_prism_memory_device};PRISM_GPU_STRICT=0"
            LABELS "python;gpu" TIMEOUT 600 SKIP_REGULAR_EXPRESSION "[0-9]+ skipped, 0 passed|^[0-9]+ skipped in")
    endforeach()
    # Single texels of an image over the texture budget, streamed and halved
    # (the CPU device reads the whole image).
    foreach(_prism_texel_device IN ITEMS cpu vulkan metal)
        if(NOT _prism_texel_device STREQUAL "cpu")
            string(TOUPPER "PRISM_ENABLE_${_prism_texel_device}" _prism_texel_enabled)
            if(NOT ${_prism_texel_enabled})
                continue()
            endif()
        endif()
        set(_name prism_python_image_texels_${_prism_texel_device})
        add_test(NAME ${_name}
            COMMAND "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider -rs
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/python/test_image_texels.py")
        set(_env ${_prism_python_test_env} "PRISM_TEST_DEVICE=${_prism_texel_device}")
        if(_prism_texel_device STREQUAL "cpu")
            list(APPEND _env "PRISM_DISABLE_VULKAN=1")
        endif()
        set_tests_properties(${_name} PROPERTIES ENVIRONMENT "${_env}" LABELS python TIMEOUT 600)
        if(NOT _prism_texel_device STREQUAL "cpu")
            set_tests_properties(${_name} PROPERTIES LABELS "python;gpu" RESOURCE_LOCK gpu)
        endif()
    endforeach()
    # Again through OpenUSD's glTF and OBJ plugins (cmake/PrismSceneLoaderTests.cmake).
    set(_prism_python_plugin_tests "")
    string(REPLACE "/python_tests" "/python_plugin_tests" _prism_python_plugin_env "${_prism_python_test_env}")
    list(APPEND _prism_python_plugin_env "PRISM_SCENE_LOADER=usd")
    if(COMMAND prism_add_scene_plugins_to_tests)
        foreach(_prism_python_test IN ITEMS backdrop cli_equivalents scene_files)
            set(_name prism_python_plugin_${_prism_python_test})
            add_test(NAME ${_name}
                COMMAND "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider -rs
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/python/test_${_prism_python_test}.py")
            set_tests_properties(${_name} PROPERTIES
                ENVIRONMENT "${_prism_python_plugin_env};PRISM_DISABLE_VULKAN=1" LABELS python TIMEOUT 600)
            list(APPEND _prism_python_plugin_tests ${_name})
        endforeach()
    endif()
    # CLI-vs-Python parity: one test per case of test_parity_python.py (the
    # case names are read from its usd_case/gltf_case/obj_case entries), each
    # rendered bit-identically by the command line and through the package. The
    # glTF and OBJ cases have a second one through the plugins.
    set(_prism_parity_python "${CMAKE_CURRENT_SOURCE_DIR}/tests/python/test_parity_python.py")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_prism_parity_python}")
    file(STRINGS "${_prism_parity_python}" _prism_parity_lines REGEX "^    (usd|gltf|obj)_case\\(\"")
    foreach(_line IN LISTS _prism_parity_lines)
        string(REGEX REPLACE "^    [a-z]+_case\\(\"([a-z0-9_]+)\".*$" "\\1" _case "${_line}")
        set(_name prism_python_parity_${_case})
        add_test(NAME ${_name}
            COMMAND "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider -rs "${_prism_parity_python}")
        set_tests_properties(${_name} PROPERTIES
            ENVIRONMENT "${_prism_python_test_env};PRISM_DISABLE_VULKAN=1;PRISM_PARITY_CASE=${_case}"
            LABELS python TIMEOUT 900
            SKIP_REGULAR_EXPRESSION "[0-9]+ skipped, 0 passed|^[0-9]+ skipped in")
        if(_line MATCHES "^    (gltf|obj)_case")
            set_property(TEST ${_name} APPEND PROPERTY ENVIRONMENT PRISM_SCENE_LOADER=native)
        endif()
        if(COMMAND prism_add_scene_plugins_to_tests AND _line MATCHES "^    (gltf|obj)_case")
            set(_name prism_python_plugin_parity_${_case})
            add_test(NAME ${_name}
                COMMAND "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider -rs "${_prism_parity_python}")
            set_tests_properties(${_name} PROPERTIES
                ENVIRONMENT "${_prism_python_plugin_env};PRISM_DISABLE_VULKAN=1;PRISM_PARITY_CASE=${_case}"
                LABELS python TIMEOUT 900)
            list(APPEND _prism_python_plugin_tests ${_name})
        endif()
    endforeach()
    if(PRISM_ENABLE_OPENVDB)
        set_tests_properties(prism_python_volume prism_python_non_ascii_folder prism_python_parity_volume_usd PROPERTIES
            FIXTURES_REQUIRED prism_volume_fixture)
    endif()
    if(_prism_python_plugin_tests)
        prism_add_scene_plugins_to_tests(${_prism_python_plugin_tests})
    endif()
    # The caches start on first use: importing the package, loading the Hydra
    # plugin, PrismRT --version/--help/--list-devices and constructing a
    # Renderer leave the platform's default cache folder (here a scratch one
    # holding an older layout) untouched; the first render then removes the
    # older layout. The test sets its own cache locations.
    add_test(NAME prism_cache_lazy_init_test
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cache/cache_lazy_init_test.py"
            $<TARGET_FILE:PrismRT> "${CMAKE_BINARY_DIR}/python" "${PRISM_USD_ROOT}/lib/python"
            $<TARGET_FILE:prism_hydra_render> "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda"
            "${CMAKE_BINARY_DIR}/cache_lazy_init/$<CONFIG>")
    set_tests_properties(prism_cache_lazy_init_test PROPERTIES
        ENVIRONMENT "${_prism_test_environment};PYTHONFAULTHANDLER=1" TIMEOUT 600
        PASS_REGULAR_EXPRESSION "cache lazy init: ok")
endif()

# The wheel target (not part of ALL): `cmake --build <build> --target prismrt_wheel`
# writes <build>/python_wheel/dist. PRISM_PYTHON_WHEEL_SPLIT writes the four
# split wheels (prismrt, prismrt-core, prismrt-mdl, prismrt-denoiser, each under
# PyPI's 100 MiB file limit; the build fails otherwise) instead of the single one.
option(PRISM_PYTHON_WHEEL_SPLIT "prismrt_wheel writes the four split wheels instead of one" OFF)
set(_prism_wheel_args --build-dir "${CMAKE_BINARY_DIR}" --config "$<CONFIG>")
if(PRISM_PYTHON_WHEEL_SPLIT)
    list(APPEND _prism_wheel_args --split)
endif()
add_custom_target(prismrt_wheel
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_wheel.py" ${_prism_wheel_args}
    DEPENDS prismrt_python
    COMMENT "Building the prismrt wheel"
    VERBATIM)
if(TARGET prism_shader_pack_run)
    add_dependencies(prismrt_wheel prism_shader_pack_run)
endif()

# The wheel (tools/build_wheel.py): built from this tree,
# installed into a fresh venv in the build directory and rendered there with
# a sanitized environment, against the build tree's images (CPU, exact).
# No package index is reached: NumPy is repacked from the build Python's installation.
if(TARGET prism_compare_images)
    # The Linux wheel build rewrites run paths with patchelf, and a wheel carries the
    # scene plugins (PRISM_USD_PBRT_ROOT, PRISM_USD_MITSUBA_ROOT, and PRISM_USD_FILEFORMATS_ROOT if
    # tools/deps.json ships them); without them the tests skip (the script exits with the skip code).
    set(_prism_wheel_env "")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        find_program(PRISM_PATCHELF patchelf HINTS ENV PATH)
        if(PRISM_PATCHELF)
            list(APPEND _prism_wheel_env "PRISM_TEST_PATCHELF=${PRISM_PATCHELF}")
        else()
            list(APPEND _prism_wheel_env "PRISM_TEST_PATCHELF=")
            message(STATUS "patchelf not found: the Python wheel install tests will be skipped (pip install patchelf)")
        endif()
    endif()
    add_test(NAME prism_python_wheel_install
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/python/wheel_install_test.py")
    set_tests_properties(prism_python_wheel_install PROPERTIES LABELS python TIMEOUT 1800 SKIP_RETURN_CODE 77
        RESOURCE_LOCK python_wheel_stage
        ENVIRONMENT "PRISM_TEST_BUILD=${CMAKE_BINARY_DIR};PRISM_TEST_CONFIG=$<CONFIG>;PRISM_TEST_SOURCE=${CMAKE_CURRENT_SOURCE_DIR};PRISM_TEST_COMPARE=$<TARGET_FILE:prism_compare_images>;PRISM_TEST_USD=1;${_prism_wheel_env}")
    # The four split wheels (--split), installed as prismrt[denoise], then
    # without prismrt-denoiser. Both tests stage in <build>/python_wheel.
    # Label ci_duplicate: CI leaves it out (-LE), since its wheel tests run
    # the same script on the split wheels it ships.
    add_test(NAME prism_python_wheel_install_split
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/python/wheel_install_test.py")
    set_tests_properties(prism_python_wheel_install_split PROPERTIES LABELS "python;ci_duplicate" TIMEOUT 1800 SKIP_RETURN_CODE 77
        RESOURCE_LOCK python_wheel_stage
        ENVIRONMENT "PRISM_TEST_BUILD=${CMAKE_BINARY_DIR};PRISM_TEST_CONFIG=$<CONFIG>;PRISM_TEST_SOURCE=${CMAKE_CURRENT_SOURCE_DIR};PRISM_TEST_COMPARE=$<TARGET_FILE:prism_compare_images>;PRISM_TEST_USD=1;PRISM_TEST_SPLIT=1;${_prism_wheel_env}")
endif()
