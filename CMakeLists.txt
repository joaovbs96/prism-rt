cmake_minimum_required(VERSION 3.24)

# A user-wide `vcpkg integrate install` on the machine injects include/library
# paths into every Visual Studio project unless the generated project opts out.
# This build takes its dependencies from CMAKE_PREFIX_PATH only; MSBuild
# integration would mix another build of them in.
if(CMAKE_GENERATOR MATCHES "^Visual Studio")
    list(APPEND CMAKE_VS_GLOBALS "VcpkgEnabled=false")
endif()

# The oldest macOS the binaries load on (ignored elsewhere). The dependency
# scripts build for the same version, and the wheel's platform tag names it.
set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "Minimum macOS version")

# The one version of PrismRT: the library (prism::Version()), the CLI banner,
# prismrt.__version__ and the wheel (tools/build_wheel.py reads these two lines).
# PRISM_VERSION_SUFFIX is the PEP 440 pre-release part ("a1" for a first alpha); empty for a final release.
project(PrismRT VERSION 1.1.0 LANGUAGES CXX)
set(PRISM_VERSION_SUFFIX "")
set(PRISM_VERSION_STRING "${PROJECT_VERSION}${PRISM_VERSION_SUFFIX}")

option(PRISM_BUILD_HYDRA "Build the optional Hydra renderer delegate" OFF)
option(PRISM_COPY_ASSETS "Copy the standalone renderer's runtime assets next to its executable" ON)
option(PRISM_INSTALL_USDVIEW_PLUGIN "Install the usdview selection extension" ON)
option(PRISM_INSTALL_ASSETS "Install bundled HDRI, material and texture assets" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED YES)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(APPLE)
    # Installed binaries find the prism libraries through the install prefix's
    # library directory only, with no absolute path: the dependencies come from
    # DYLD_LIBRARY_PATH (prism_env.sh), and the package and the wheel place
    # them beside the binaries and rewrite the rpaths. The build tree keeps the
    # directories it links against.
    set(CMAKE_INSTALL_RPATH "@loader_path/../lib")
elseif(UNIX)
    # The same on Linux: without it, installed binaries carry no RUNPATH and
    # find neither the prism libraries nor their dependencies.
    include(GNUInstallDirs)
    set(CMAKE_INSTALL_RPATH_USE_LINK_PATH ON)
    set(CMAKE_INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
    # The build tree's binaries find the prism libraries of the build tree relative to themselves
    # ($ORIGIN), so they name no build directory (prism_binary_build_paths_test).
    set(CMAKE_BUILD_RPATH_USE_ORIGIN ON)
endif()

# Keep multi-config consumers aligned with the installed RelWithDebInfo
# dependency builds while allowing their Release libraries as a fallback.
set(CMAKE_MAP_IMPORTED_CONFIG_MINSIZEREL "RelWithDebInfo;Release")
set(CMAKE_MAP_IMPORTED_CONFIG_RELEASE "RelWithDebInfo;Release")
set(CMAKE_MAP_IMPORTED_CONFIG_DEBUG "Debug;RelWithDebInfo;Release")
set(CMAKE_MAP_IMPORTED_CONFIG_RELWITHDEBINFO "RelWithDebInfo;Release")
if(MSVC)
    # OpenSubdiv headers use M_PI.
    add_compile_definitions(_USE_MATH_DEFINES)
    # USD template-heavy sources exceed the default object section limit.
    add_compile_options(/bigobj)
    # Visual Studio projects compile their files one at a time without /MP
    # (--parallel only runs projects side by side); Ninja runs one compiler per
    # file and is parallel per file already.
    if(CMAKE_GENERATOR MATCHES "Visual Studio")
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/MP>)
    endif()
    # RelWithDebInfo (the configuration that matches the dependency builds)
    # defaults to /Ob1, which expands only functions marked inline; the CPU
    # render loop calls many small unmarked helpers, so it takes Release's
    # /Ob2. Inline expansion does not change the ABI or floating-point results.
    string(REPLACE "/Ob1" "/Ob2" CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO}")
    # CMake gives RelWithDebInfo "/debug /INCREMENTAL": incremental linking routes
    # calls inside a DLL through jump thunks, and /debug turns off unreferenced-function
    # removal and identical-code folding. Link non-incrementally with both, and give
    # every function its own section (/Gy) so they can be dropped and folded.
    string(APPEND CMAKE_CXX_FLAGS_RELWITHDEBINFO " /Gy")
    foreach(_kind EXE SHARED MODULE)
        string(REGEX REPLACE "/INCREMENTAL(:NO)?" "" CMAKE_${_kind}_LINKER_FLAGS_RELWITHDEBINFO "${CMAKE_${_kind}_LINKER_FLAGS_RELWITHDEBINFO}")
        string(APPEND CMAKE_${_kind}_LINKER_FLAGS_RELWITHDEBINFO " /INCREMENTAL:NO /OPT:REF /OPT:ICF")
    endforeach()
    option(PRISM_CPU_AVX2 "Compile the project's own code with /arch:AVX2 (the binaries then need an AVX2 CPU)" OFF)
    # The debug directory of each binary names its PDB by file name only, not by
    # the absolute path of the build tree.
    if(CMAKE_GENERATOR MATCHES "^Visual Studio")
      # CMake writes a percent sign in a project's link options as two, and
      # the linker then receives %%%%_PDB%%%% and embeds a name with percent
      # signs around it. A props file that MSBuild imports for every project
      # of the build tree passes the option with the sign escaped as %25.
      file(WRITE "${CMAKE_BINARY_DIR}/Directory.Build.props"
"<Project>
  <ItemDefinitionGroup>
    <Link>
      <AdditionalOptions>%(AdditionalOptions) /PDBALTPATH:%25_PDB%25</AdditionalOptions>
    </Link>
  </ItemDefinitionGroup>
</Project>
")
    else()
      add_link_options("/PDBALTPATH:%_PDB%")
    endif()
    # __FILE__ in the macros of OpenUSD (compiled into the targets that use them)
    # would otherwise carry the absolute path of the source tree.
    file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}" _prism_source_native)
    set(PRISM_TRIM_SOURCE_PATH_OPTION "/d1trimfile:${_prism_source_native}\\")
    if(PRISM_CPU_AVX2)
        add_compile_options(/arch:AVX2)
    endif()
endif()
# Whole-program optimisation across the core library's translation units (CPU
# render loop, integrator, MDL glue; cmake/PrismCore.cmake). The front ends and
# tests only call into the core, so they keep ordinary links. MSVC: on by
# default, because the link-time code generator inlines across the core's
# translation units and the calls out of them. GCC and Clang: opt-in, because
# the hot loop is one translation unit already, its calls out go through
# virtual functions or into other shared libraries, and the link takes longer
# without making CPU renders faster.
if(MSVC)
    option(PRISM_LTCG "Build the core library with link-time code generation (Release and RelWithDebInfo)" ON)
else()
    option(PRISM_LTCG "Build the core library with link-time optimisation (Release and RelWithDebInfo)" OFF)
endif()
if(PRISM_LTCG)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT _prism_ipo_supported OUTPUT _prism_ipo_output LANGUAGES CXX)
    if(NOT _prism_ipo_supported)
        message(FATAL_ERROR "PRISM_LTCG: the compiler does not support link-time optimisation: ${_prism_ipo_output}")
    endif()
endif()
if(WIN32)
    # windows.h (pulled in by classic TBB and others) must not define min/max macros.
    add_compile_definitions(NOMINMAX)
endif()
if(NOT MSVC)
    # System packages such as Apple's OpenGL framework only provide a
    # configuration-less location; an empty entry selects it as last resort.
    foreach(_config MINSIZEREL RELEASE DEBUG RELWITHDEBINFO)
        set(CMAKE_MAP_IMPORTED_CONFIG_${_config} "${CMAKE_MAP_IMPORTED_CONFIG_${_config}};")
    endforeach()
endif()

# Versions come from tools/deps.json; checked below once the packages are found.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismDeps.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismDepsBundle.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismInternalHeaders.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismSamples.cmake")

# Optional per-machine hints live in the ignored cmake/PrismLocalDependencies.cmake.
# Normal package discovery through CMAKE_PREFIX_PATH remains the portable default.
# PRISM_LOCAL_DEPENDENCIES (cache or environment variable; relative to this
# directory) names another hints file, for example one per Python version.
set(PRISM_LOCAL_DEPENDENCIES "" CACHE FILEPATH "Local dependency hints file (default: cmake/PrismLocalDependencies.cmake)")
if(NOT PRISM_LOCAL_DEPENDENCIES AND DEFINED ENV{PRISM_LOCAL_DEPENDENCIES})
    set(PRISM_LOCAL_DEPENDENCIES "$ENV{PRISM_LOCAL_DEPENDENCIES}")
endif()
if(PRISM_LOCAL_DEPENDENCIES)
    get_filename_component(_prism_local_dependencies "${PRISM_LOCAL_DEPENDENCIES}" ABSOLUTE
        BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    if(NOT EXISTS "${_prism_local_dependencies}")
        message(FATAL_ERROR "PRISM_LOCAL_DEPENDENCIES: ${_prism_local_dependencies} does not exist")
    endif()
    include("${_prism_local_dependencies}")
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismLocalDependencies.cmake")
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismLocalDependencies.cmake")
endif()
# The pbrt-v4 and Mitsuba 3 scene plugins (tools/build_scene_plugins.py): the
# wheel and the packages carry them, and CTest tests them.
set(PRISM_USD_PBRT_ROOT "$ENV{PRISM_USD_PBRT_ROOT}" CACHE PATH "usd-pbrt install prefix")
set(PRISM_USD_MITSUBA_ROOT "$ENV{PRISM_USD_MITSUBA_ROOT}" CACHE PATH "usd-mitsuba install prefix")
# The glTF and OBJ file format plugins: CTest tests the CLI with them.
set(PRISM_USD_FILEFORMATS_ROOT "$ENV{PRISM_USD_FILEFORMATS_ROOT}" CACHE PATH "glTF and OBJ file format plugins' install prefix")
# Embree: PRISM_EMBREE_ROOT (the install prefix) finds embree_DIR here, so a
# hints file, or a -C cache file that runs before the functions above exist,
# only names the prefix. An explicit embree_DIR wins.
set(PRISM_EMBREE_ROOT "$ENV{PRISM_EMBREE_ROOT}" CACHE PATH "Embree install prefix (embree_DIR is found under lib/cmake)")
if(PRISM_EMBREE_ROOT AND NOT embree_DIR)
    prism_find_embree_dir(_prism_embree_dir "${PRISM_EMBREE_ROOT}")
    if(_prism_embree_dir)
        set(embree_DIR "${_prism_embree_dir}" CACHE PATH "Embree package config" FORCE)
    endif()
endif()
set(MDL_SDK_DIR "" CACHE PATH "NVIDIA MDL SDK root (required)")
set(PRISM_MATERIALX_LIBRARY_PATH "" CACHE PATH "MaterialX standard library directory")
set(PRISM_MATERIALX_MDL "" CACHE PATH "MaterialX MDL library directory")

set(TINYGLTF_HEADER_ONLY ON CACHE INTERNAL "" FORCE)
set(TINYGLTF_INSTALL OFF CACHE INTERNAL "" FORCE)
set(TINYGLTF_BUILD_LOADER_EXAMPLE OFF CACHE INTERNAL "" FORCE)
add_subdirectory(external/tinygltf)

set(TINYOBJLOADER_BUILD_TEST_LOADER OFF CACHE INTERNAL "" FORCE)
add_subdirectory(external/tinyobj)

# Threads::Threads as -pthread, not -lpthread: before glibc 2.34 std::call_once needs
# libpthread, and with --as-needed the linker drops a -lpthread that only satisfies
# weak references (std::call_once then throws std::system_error). Set before the
# first find_package(Threads), which the dependency packages make.
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
find_package(OpenImageIO CONFIG REQUIRED)
# zstd for the GPU texture copies (src/texture/gpu_file_format.cpp) and the OpenEXR core
# reader that rebuilds them from prepared .tx.exr files
# (src/texture/gpu_prepared.cpp); the image libraries' prefix has both (tools/deps.json image_deps).
find_package(zstd CONFIG REQUIRED)
find_package(OpenEXR CONFIG REQUIRED)
# Colour management (src/color), from the same prefix.
find_package(OpenColorIO CONFIG REQUIRED)
# KTX2 textures (glTF KHR_texture_basisu; src/texture/ktx2_image.cpp): Khronos
# libktx, built with the image libraries (tools/build_image_deps_linux.sh). Optional:
# without it a KTX2 texture is reported and skipped.
find_package(Ktx CONFIG QUIET)
option(PRISM_ENABLE_KTX "Read KTX2 textures with Khronos libktx" ${Ktx_FOUND})
if(PRISM_ENABLE_KTX AND NOT TARGET KTX::ktx)
    message(FATAL_ERROR "PRISM_ENABLE_KTX needs libktx (tools/deps.json image_deps); or set PRISM_ENABLE_KTX=OFF.")
endif()
if(PRISM_ENABLE_KTX)
    # KTX::ktx requires c_std_11 of its users, which needs the C language.
    enable_language(C)
endif()
message(STATUS "PrismRT: KTX2 textures ${PRISM_ENABLE_KTX}")
find_package(embree 4 REQUIRED)
find_package(TBB REQUIRED CONFIG)
find_package(OpenGL REQUIRED)
find_package(pxr REQUIRED)
# The build machine's paths in the binaries: __FILE__ (diagnostics, also of OpenUSD's headers) and
# debug information name the source tree, the build tree and OpenUSD relative to them instead.
# Later maps win where two match (the build tree lies in the source tree).
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(PRISM_FILE_PREFIX_MAP_OPTIONS "-ffile-prefix-map=${CMAKE_SOURCE_DIR}=." "-ffile-prefix-map=${CMAKE_BINARY_DIR}=build")
    if(pxr_DIR)
        list(APPEND PRISM_FILE_PREFIX_MAP_OPTIONS "-ffile-prefix-map=${pxr_DIR}=openusd")
    endif()
    add_compile_options(${PRISM_FILE_PREFIX_MAP_OPTIONS})
elseif(MSVC)
    # Every target, not only those that use OpenUSD's macros (PRISM_TRIM_SOURCE_PATH_OPTION above).
    add_compile_options("${PRISM_TRIM_SOURCE_PATH_OPTION}")
    # __FILE__ in the headers of the dependencies (OpenUSD's TF_ macros, TBB, MaterialX, Embree)
    # expands, in the targets that include them, to the dependency's install prefix; trim those too.
    set(_prism_dep_roots "${pxr_DIR}" "${TBB_DIR}" "${MaterialX_DIR}" "${embree_DIR}" "${OpenSubdiv_DIR}"
        "${OpenImageDenoise_DIR}" "${MDL_SDK_DIR}" ${CMAKE_PREFIX_PATH})
    set(_prism_dep_trim "")
    foreach(_root IN LISTS _prism_dep_roots)
        if(_root STREQUAL "")
            continue()
        endif()
        file(TO_CMAKE_PATH "${_root}" _root)
        # A package config directory (<prefix>/lib/cmake/<name>) stands for its prefix.
        string(REGEX REPLACE "/(lib|lib64|share|cmake)/.*$" "" _root "${_root}")
        string(REGEX REPLACE "/+$" "" _root "${_root}")
        file(TO_NATIVE_PATH "${_root}" _root_native)
        set(_option "/d1trimfile:${_root_native}\\")
        if(NOT _root_native STREQUAL "" AND NOT _option IN_LIST _prism_dep_trim)
            list(APPEND _prism_dep_trim "${_option}")
        endif()
    endforeach()
    add_compile_options(${_prism_dep_trim})
    set(_prism_dep_roots_checked "")
    foreach(_root IN LISTS _prism_dep_roots)
        if(NOT _root STREQUAL "")
            string(REGEX REPLACE "/(lib|lib64|share|cmake)/.*$" "" _root "${_root}")
            list(APPEND _prism_dep_roots_checked "${_root}")
        endif()
    endforeach()
endif()
# OpenUSD's installed hdx target records how the OpenUSD build linked its
# OpenColorIO. PrismRT links its own OpenColorIO package, so the imported target
# is rewritten here (the installed files stay as built):
# - Windows: the absolute OpenColorIO import library becomes
#   OpenColorIO::OpenColorIO and that prefix's include directory is dropped, so
#   one OpenColorIO DLL is loaded and the build does not depend on the OpenUSD
#   build's OpenColorIO prefix.
# - macOS (a static OpenColorIO, tools/ci/build_usd_stack_macos.sh): the
#   archives of OpenColorIO's link closure loaded hidden into libusd_hdx
#   (-Wl,-load_hidden,<archive>), the frameworks they need
#   (-Wl,-framework,<name>) and OpenColorIO's include directory are dropped:
#   libusd_hdx already contains them.
if(TARGET hdx)
    set(_prism_hdx_ocio_includes "")
    get_target_property(_prism_hdx_links hdx INTERFACE_LINK_LIBRARIES)
    if(_prism_hdx_links)
        set(_prism_hdx_fixed "")
        foreach(_item IN LISTS _prism_hdx_links)
            if(_item MATCHES "^(.*)/lib/OpenColorIO\\.lib$")
                list(APPEND _prism_hdx_ocio_includes "${CMAKE_MATCH_1}/include")
                list(APPEND _prism_hdx_fixed OpenColorIO::OpenColorIO)
            elseif(_item MATCHES "/OpenColorIO\\.lib$")
                list(APPEND _prism_hdx_fixed OpenColorIO::OpenColorIO)
            elseif(APPLE AND _item MATCHES "^-Wl,-load_hidden,(.*)/lib/libOpenColorIO\\.a$")
                list(APPEND _prism_hdx_ocio_includes "${CMAKE_MATCH_1}/include")
            elseif(APPLE AND _item MATCHES "^-Wl,-(load_hidden|framework),")
                # dropped: libusd_hdx contains it
            else()
                list(APPEND _prism_hdx_fixed "${_item}")
            endif()
        endforeach()
        set_property(TARGET hdx PROPERTY INTERFACE_LINK_LIBRARIES "${_prism_hdx_fixed}")
    endif()
    foreach(_property INTERFACE_INCLUDE_DIRECTORIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES)
        get_target_property(_prism_hdx_dirs hdx ${_property})
        if(_prism_hdx_dirs AND _prism_hdx_ocio_includes)
            list(REMOVE_ITEM _prism_hdx_dirs ${_prism_hdx_ocio_includes})
            set_property(TARGET hdx PROPERTY ${_property} "${_prism_hdx_dirs}")
        endif()
    endforeach()
endif()
find_package(OpenSubdiv CONFIG REQUIRED)
# Shared OpenSubdiv builds export osdCPU, static builds osdCPU_static.
if(TARGET OpenSubdiv::osdCPU)
    set(PRISM_OSD_CPU_TARGET OpenSubdiv::osdCPU)
else()
    set(PRISM_OSD_CPU_TARGET OpenSubdiv::osdCPU_static)
endif()
# The exported config of MaterialX before 1.39.5 links X11::X11 on Linux without
# looking for it.
if(UNIX AND NOT APPLE AND NOT TARGET X11::X11)
    find_package(X11 QUIET)
endif()
find_package(MaterialX REQUIRED)
# libpython (Development.Embed) is optional: the manylinux images' CPython
# links it statically and ships no library, and only an OpenUSD built with
# Python bindings, or PRISM_LINK_PYTHON_IN_EXECUTABLES, links it.
find_package(Python3 COMPONENTS Interpreter Development.Module REQUIRED OPTIONAL_COMPONENTS Development.Embed)
# Denoising (docs/denoising.md): Intel Open Image Denoise's CPU device,
# optional. tools/ci/build_oidn.ps1 builds it against this oneTBB.
find_package(OpenImageDenoise 2 CONFIG QUIET)
if(OpenImageDenoise_FOUND)
    set(_prism_oidn_default ON)
else()
    set(_prism_oidn_default OFF)
endif()
option(PRISM_ENABLE_OIDN "Build the Open Image Denoise denoiser (default: ON when found)" ${_prism_oidn_default})
if(PRISM_ENABLE_OIDN)
    find_package(OpenImageDenoise 2 CONFIG REQUIRED)
endif()
# The Vulkan device's denoiser: nvpro-samples' vk_oidn (OIDN's network as
# Vulkan compute), its prebuilt SDK package with OIDN's guide prefilter
# networks packed beside it (tools/ci/fetch_vk_oidn.ps1). Optional; needs
# OIDN (the CPU fallback) and the Vulkan device.
find_package(vk_oidn 0.2 CONFIG QUIET)
if(vk_oidn_FOUND AND PRISM_ENABLE_OIDN)
    set(_prism_vk_oidn_default ON)
else()
    set(_prism_vk_oidn_default OFF)
endif()
option(PRISM_ENABLE_VK_OIDN "Denoise on the Vulkan device with vk_oidn (default: ON when found)"
    ${_prism_vk_oidn_default})
set(PRISM_VK_OIDN_ROOT "")
if(PRISM_ENABLE_VK_OIDN)
    if(NOT PRISM_ENABLE_OIDN)
        message(FATAL_ERROR "PRISM_ENABLE_VK_OIDN needs Open Image Denoise (PRISM_ENABLE_OIDN)")
    endif()
    find_package(vk_oidn 0.2 CONFIG REQUIRED)
    get_filename_component(PRISM_VK_OIDN_ROOT "${vk_oidn_DIR}/../../.." ABSOLUTE)
endif()
# OpenVDB (.vdb reading) and the NanoVDB headers: tools/build_openvdb_windows.ps1, tools/deps.json
# openvdb. Off by default; ON defines the target prism_openvdb for the code that reads volumes.
option(PRISM_ENABLE_OPENVDB "Build with OpenVDB and NanoVDB (volume grids)" OFF)
if(PRISM_ENABLE_OPENVDB)
    # OpenVDB's shared target lists ZLIB::ZLIB without its package config finding it.
    find_package(ZLIB REQUIRED)
    find_package(OpenVDB CONFIG REQUIRED COMPONENTS openvdb)
    # NanoVDB's own target also defines NANOVDB_USE_BLOSC and _ZIP (file I/O), which need libraries
    # this build does not link; only its headers (beside OpenVDB's) are used.
    add_library(prism_openvdb INTERFACE)
    target_link_libraries(prism_openvdb INTERFACE OpenVDB::openvdb)
    # NanoVDB's headers test __cplusplus, which MSVC reports as 199711 without this.
    target_compile_options(prism_openvdb INTERFACE $<$<CXX_COMPILER_ID:MSVC>:/Zc:__cplusplus>)
    # Enables NanoVDB's conversion from OpenVDB grids.
    target_compile_definitions(prism_openvdb INTERFACE NANOVDB_USE_OPENVDB)
    # The runtime library's directory, from the imported target (the DLL in bin on Windows, the
    # shared library in lib or lib64 elsewhere); else the prefix's bin or library directory.
    set(PRISM_OPENVDB_RUNTIME "")
    foreach(_prism_openvdb_property IMPORTED_LOCATION_RELEASE IMPORTED_LOCATION_RELWITHDEBINFO
                                    IMPORTED_LOCATION_NOCONFIG IMPORTED_LOCATION)
        get_target_property(_prism_openvdb_location OpenVDB::openvdb ${_prism_openvdb_property})
        if(_prism_openvdb_location AND NOT PRISM_OPENVDB_RUNTIME)
            get_filename_component(PRISM_OPENVDB_RUNTIME "${_prism_openvdb_location}" DIRECTORY)
        endif()
    endforeach()
    if(NOT PRISM_OPENVDB_RUNTIME)
        if(WIN32)
            get_filename_component(PRISM_OPENVDB_RUNTIME "${OpenVDB_DIR}/../../../bin" ABSOLUTE)
        else()
            get_filename_component(PRISM_OPENVDB_RUNTIME "${OpenVDB_DIR}/../.." ABSOLUTE)
        endif()
    endif()
else()
    set(PRISM_OPENVDB_RUNTIME "")
endif()
prism_check_dependency_versions()

# OpenUSD built against a Python whose interpreter statically links libpython
# (PXR_PY_UNDEFINED_DYNAMIC_LOOKUP) leaves Python symbols unresolved in its
# libraries. Executables must then provide libpython themselves, while the
# hdPrism plugin must not, since usdview's interpreter already provides it.
if(APPLE)
    set(_prism_link_python_default ON)
else()
    set(_prism_link_python_default OFF)
endif()
option(PRISM_LINK_PYTHON_IN_EXECUTABLES
    "Link libpython into executables (OpenUSD built with undefined dynamic Python lookup)"
    ${_prism_link_python_default})
if(PRISM_LINK_PYTHON_IN_EXECUTABLES AND NOT WIN32 AND Python3_LIBRARIES)
    foreach(_python_library IN LISTS Python3_LIBRARIES)
        get_filename_component(_python_library_dir "${_python_library}" DIRECTORY)
        if(APPLE)
            # The build tree's rpath only: installed binaries keep no absolute path.
            string(APPEND CMAKE_EXE_LINKER_FLAGS " \"${_python_library}\"")
            list(APPEND CMAKE_BUILD_RPATH "${_python_library_dir}")
        else()
            string(APPEND CMAKE_EXE_LINKER_FLAGS
                " \"${_python_library}\" -Wl,-rpath,\"${_python_library_dir}\"")
        endif()
    endforeach()
endif()

set(PRISM_USD_ROOT "${pxr_DIR}")
set(PRISM_OPENSUBDIV_ROOT "" CACHE PATH "OpenSubdiv runtime installation prefix used by OpenUSD")
if(NOT PRISM_OPENSUBDIV_ROOT AND OpenSubdiv_DIR)
    get_filename_component(_opensubdiv_dir "${OpenSubdiv_DIR}" DIRECTORY)
    get_filename_component(_opensubdiv_dir "${_opensubdiv_dir}" DIRECTORY)
    get_filename_component(PRISM_OPENSUBDIV_ROOT "${_opensubdiv_dir}" DIRECTORY)
endif()
set(PRISM_MATERIALX_ROOT "" CACHE PATH "MaterialX installation prefix for runtime data")
if(NOT PRISM_MATERIALX_ROOT AND MaterialX_DIR)
    get_filename_component(_mtlx_runtime_dir "${MaterialX_DIR}" DIRECTORY)
    get_filename_component(_mtlx_runtime_dir "${_mtlx_runtime_dir}" DIRECTORY)
    get_filename_component(PRISM_MATERIALX_ROOT "${_mtlx_runtime_dir}" DIRECTORY)
endif()
set(PRISM_MATERIALX_LIBRARY_PATH "" CACHE PATH "MaterialX standard library directory")
set(PRISM_MATERIALX_MDL "" CACHE PATH "MaterialX MDL library directory")
if(NOT PRISM_MATERIALX_LIBRARY_PATH AND PRISM_MATERIALX_ROOT AND
   EXISTS "${PRISM_MATERIALX_ROOT}/libraries")
    set(PRISM_MATERIALX_LIBRARY_PATH "${PRISM_MATERIALX_ROOT}/libraries")
endif()
if(NOT PRISM_MATERIALX_MDL AND PRISM_MATERIALX_LIBRARY_PATH AND
   EXISTS "${PRISM_MATERIALX_LIBRARY_PATH}/mdl")
    set(PRISM_MATERIALX_MDL "${PRISM_MATERIALX_LIBRARY_PATH}/mdl")
endif()
set(PRISM_TBB_REDIST "" CACHE PATH "oneTBB runtime directory")
set(PRISM_EMBREE_RUNTIME_DIR "" CACHE PATH "Embree runtime directory")
set(PRISM_EMBREE_BUILD_RUNTIME "" CACHE PATH "Embree build runtime directory")
set(PRISM_IMAGE_DEPS_BIN "" CACHE PATH "Runtime DLL directory of the image libraries (OpenImageIO, OpenColorIO, ...)")
if(NOT PRISM_TBB_REDIST AND DEFINED ENV{PRISM_TBB_REDIST})
    set(PRISM_TBB_REDIST "$ENV{PRISM_TBB_REDIST}")
endif()
if(NOT PRISM_EMBREE_RUNTIME_DIR AND DEFINED ENV{PRISM_EMBREE_RUNTIME_DIR})
    set(PRISM_EMBREE_RUNTIME_DIR "$ENV{PRISM_EMBREE_RUNTIME_DIR}")
elseif(NOT PRISM_EMBREE_RUNTIME_DIR AND DEFINED ENV{PRISM_EMBREE_ROOT})
    set(PRISM_EMBREE_RUNTIME_DIR "$ENV{PRISM_EMBREE_ROOT}")
endif()
if(NOT PRISM_EMBREE_BUILD_RUNTIME AND DEFINED ENV{PRISM_EMBREE_BUILD_RUNTIME})
    set(PRISM_EMBREE_BUILD_RUNTIME "$ENV{PRISM_EMBREE_BUILD_RUNTIME}")
endif()
# OIDN's DLLs (OpenImageDenoise*.dll; the device DLLs load from beside them).
set(PRISM_OIDN_RUNTIME "" CACHE PATH "Open Image Denoise runtime directory")
if(PRISM_ENABLE_OIDN AND NOT PRISM_OIDN_RUNTIME)
    get_target_property(_prism_oidn_dll OpenImageDenoise IMPORTED_LOCATION_RELEASE)
    if(_prism_oidn_dll)
        get_filename_component(PRISM_OIDN_RUNTIME "${_prism_oidn_dll}" DIRECTORY)
    endif()
endif()
if(NOT PRISM_IMAGE_DEPS_BIN AND DEFINED ENV{PRISM_IMAGE_DEPS_BIN})
    set(PRISM_IMAGE_DEPS_BIN "$ENV{PRISM_IMAGE_DEPS_BIN}")
endif()
if(NOT PRISM_IMAGE_DEPS_BIN AND OpenImageIO_DIR)
    get_filename_component(_oiio_prefix "${OpenImageIO_DIR}" DIRECTORY)
    get_filename_component(_oiio_prefix "${_oiio_prefix}" DIRECTORY)
    if(EXISTS "${_oiio_prefix}/bin")
        set(PRISM_IMAGE_DEPS_BIN "${_oiio_prefix}/bin")
    endif()
endif()
set(PRISM_PYTHON_ROOT "" CACHE PATH "Python runtime root used by OpenUSD")
if(NOT PRISM_PYTHON_ROOT AND Python3_EXECUTABLE)
    get_filename_component(PRISM_PYTHON_ROOT "${Python3_EXECUTABLE}" DIRECTORY)
    # A virtual environment's python.exe is a launcher: python3*.dll, which prism_usd.dll and OpenUSD
    # load, is in the installation the environment was made from.
    if(WIN32 AND Python3_RUNTIME_LIBRARY_RELEASE)
        get_filename_component(_prism_python_dll_dir "${Python3_RUNTIME_LIBRARY_RELEASE}" DIRECTORY)
        if(EXISTS "${_prism_python_dll_dir}/python.exe")
            set(PRISM_PYTHON_ROOT "${_prism_python_dll_dir}")
        endif()
    endif()
endif()
foreach(_runtime_path IN ITEMS PRISM_USD_ROOT PRISM_OPENSUBDIV_ROOT PRISM_MATERIALX_ROOT PRISM_MATERIALX_LIBRARY_PATH PRISM_MATERIALX_MDL MDL_SDK_DIR PRISM_TBB_REDIST PRISM_EMBREE_RUNTIME_DIR PRISM_EMBREE_BUILD_RUNTIME PRISM_IMAGE_DEPS_BIN PRISM_PYTHON_ROOT PRISM_OIDN_RUNTIME PRISM_VK_OIDN_ROOT PRISM_OPENVDB_RUNTIME)
    file(TO_CMAKE_PATH "${${_runtime_path}}" ${_runtime_path}_JSON)
endforeach()
# prism-runtime.json is written after the targets (below), which its libraryDirs come from.

# OpenUSD exports Python3::Python for its bindings. On Windows FindPython3
# may expose only the active RelWithDebInfo configuration, while Visual Studio
# generators validate every configuration during generation. Map the missing
# configurations to the same Python installation used to build OpenUSD.
if(WIN32 AND TARGET Python3::Python)
    foreach(_config DEBUG RELEASE MINSIZEREL RELWITHDEBINFO)
        set_property(TARGET Python3::Python PROPERTY
            IMPORTED_IMPLIB_${_config} "${Python3_LIBRARY_RELEASE}")
        set_property(TARGET Python3::Python PROPERTY
            IMPORTED_LOCATION_${_config} "${Python3_RUNTIME_LIBRARY_RELEASE}")
    endforeach()
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismCore.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismShaderCheck.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismShaderPack.cmake")

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismModules.cmake")

if(PRISM_BUILD_HYDRA)
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismParity.cmake")
    set(PRISM_HYDRA_RESOURCES_DIR "${CMAKE_BINARY_DIR}/hydra/resources")
    add_subdirectory(src/hydra)
    enable_testing()
    # Keep the original MaterialX compatibility regressions in clean builds.
    add_subdirectory(tests "${CMAKE_BINARY_DIR}/materialx-tests")

    # The core library builds without USD (cmake/PrismCoreWithoutUsd.cmake).
    prism_add_core_without_usd_test()

    # The docs, tools/deps.json, the lock file and the submodule's pins agree.
    add_test(NAME prism_deps_consistency_test
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_deps.py")

    # The packages, wheels and environment scripts point OpenUSD's MaterialX plugin at the
    # MaterialX libraries they ship (PXR_MTLX_STDLIB_SEARCH_PATHS).
    add_test(NAME prism_package_environment_test
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_package_environment.py")

    # Every #include points to the same or a lower source layer (docs/building.md).
    add_test(NAME prism_layering_test
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_layers.py")

    # The debug directory of each binary names its PDB by file name only.
    if(MSVC)
        set(_prism_pdb_binaries)
        foreach(_target IN ITEMS prism prism_usd PrismRT hdPrism hdPrismImaging)
            if(TARGET ${_target})
                list(APPEND _prism_pdb_binaries "$<TARGET_FILE:${_target}>")
            endif()
        endforeach()
        add_test(NAME prism_pdb_names_test
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_pdb_names.py"
                ${_prism_pdb_binaries})
    endif()

    # A separate project compiles the public headers from an install of the
    # prism_headers component (no src/) and links the prism import library.
    add_test(NAME prism_sdk_consumer_test
        COMMAND "${CMAKE_COMMAND}" -DBUILD_DIR=${CMAKE_BINARY_DIR} -DCONFIG=$<CONFIG>
                -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/sdk_consumer
                -DWORK=${CMAKE_BINARY_DIR}/sdk_consumer
                "-DGENERATOR=${CMAKE_GENERATOR}" "-DPLATFORM=${CMAKE_GENERATOR_PLATFORM}"
                "-DTOOLSET=${CMAKE_GENERATOR_TOOLSET}" -DLIBRARY=$<TARGET_LINKER_FILE:prism>
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/sdk_consumer/run_consumer_test.cmake")
    # The installed CMake package (cmake/PrismPackage.cmake): a full install into another prefix, and
    # a project that finds it with every component, builds and runs (a CPU render through the core).
    # The components' packages are found as this build found them.
    set(_prism_package_dirs "")
    foreach(_package IN ITEMS pxr MaterialX OpenImageIO OpenColorIO OpenEXR Imath TBB OpenSubdiv embree)
        if(${_package}_DIR)
            list(APPEND _prism_package_dirs "${_package}=${${_package}_DIR}")
        endif()
    endforeach()
    # The SDK of a release package (the prism_sdk component, which the packaging scripts add): a project
    # that finds it alone and renders on the CPU through Prism::prism.
    add_test(NAME prism_sdk_release_test
        COMMAND "${CMAKE_COMMAND}" -DBUILD_DIR=${CMAKE_BINARY_DIR} -DCONFIG=$<CONFIG>
                -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/sdk_release
                -DWORK=${CMAKE_BINARY_DIR}/sdk_release
                "-DGENERATOR=${CMAKE_GENERATOR}" "-DPLATFORM=${CMAKE_GENERATOR_PLATFORM}"
                "-DTOOLSET=${CMAKE_GENERATOR_TOOLSET}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/sdk_release/run_release_test.cmake")
    set_tests_properties(prism_sdk_release_test PROPERTIES TIMEOUT 1200
        PASS_REGULAR_EXPRESSION "sdk release: ok")
    # macOS: the Python this build used (interpreter and root), for OpenUSD's Python dependency, which
    # the default search there often misses.
    set(_prism_package_python "")
    if(APPLE AND Python3_EXECUTABLE)
        list(APPEND _prism_package_python "-DPYTHON=${Python3_EXECUTABLE}")
        if(Python3_ROOT_DIR)
            list(APPEND _prism_package_python "-DPYTHON_ROOT=${Python3_ROOT_DIR}")
        endif()
    endif()
    add_test(NAME prism_sdk_package_test
        COMMAND "${CMAKE_COMMAND}" -DBUILD_DIR=${CMAKE_BINARY_DIR} -DCONFIG=$<CONFIG>
                -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/sdk_package
                -DWORK=${CMAKE_BINARY_DIR}/sdk_package
                "-DGENERATOR=${CMAKE_GENERATOR}" "-DPLATFORM=${CMAKE_GENERATOR_PLATFORM}"
                "-DTOOLSET=${CMAKE_GENERATOR_TOOLSET}" "-DDEPENDENCY_PREFIXES=${CMAKE_PREFIX_PATH}"
                "-DPACKAGE_DIRS=${_prism_package_dirs}" ${_prism_package_python}
                "-DRENDER_SCENE=${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/CornellBox.usda"
                -DRENDER_CAMERA=/World/Camera "-DRENDER_SIZE=64 64" -DRENDER_SPP=16
                "-DRENDER_OUTPUT=${CMAKE_BINARY_DIR}/sdk_render/sdk.exr"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/sdk_package/run_package_test.cmake")
    set_tests_properties(prism_sdk_package_test PROPERTIES TIMEOUT 1200
        PASS_REGULAR_EXPRESSION "sdk package: ok")

    # Render tests pin their sampling: a fixed sample count without adaptive
    # sampling (the default since adaptive sampling is on, render_defaults.h),
    # so their images and run times do not follow the defaults.
    set(_prism_fixed_sampling --adaptive-threshold 0)
    # Tests that compare renders exactly must not depend on whether the CPU
    # preview covered a slow GPU preparation.
    set(_prism_test_environment "PXR_PLUGINPATH_NAME=${PRISM_HYDRA_RESOURCES_DIR}"
        "PRISM_GPU_PREPARATION_PREVIEW=0")
    if(PRISM_MATERIALX_LIBRARY_PATH)
        list(APPEND _prism_test_environment
            "PRISM_MATERIALX_LIBRARY_PATH=${PRISM_MATERIALX_LIBRARY_PATH}")
    endif()
    if(PRISM_MATERIALX_MDL)
        list(APPEND _prism_test_environment "PRISM_MATERIALX_MDL=${PRISM_MATERIALX_MDL}")
    endif()
    if(MDL_SDK_DIR)
        list(APPEND _prism_test_environment "MDL_SDK_ROOT=${MDL_SDK_DIR}")
    endif()
    # A build that does not embed the configured DXC finds it, as the packages do, through PRISM_DXC_DEFAULT.
    if(NOT PRISM_EMBED_BUILD_PATHS AND PRISM_DXC_EXECUTABLE)
        list(APPEND _prism_test_environment "PRISM_DXC_DEFAULT=${PRISM_DXC_EXECUTABLE}")
    endif()

    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismHydraTests.cmake")

    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismTests.cmake")
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismHydraMaterialTests.cmake")
endif()

# Tests of the cache environment itself: the default shared directory, and a
# directory of the test's own.
add_test(NAME prism_test_cache_env_default
    COMMAND ${CMAKE_COMMAND} "-DEXPECT=${CMAKE_BINARY_DIR}/test-cache"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cache/check_cache_env.cmake")
add_test(NAME prism_test_cache_env_own
    COMMAND ${CMAKE_COMMAND} "-DEXPECT=${CMAKE_BINARY_DIR}/own-test-cache"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cache/check_cache_env.cmake")
set_tests_properties(prism_test_cache_env_own PROPERTIES
    ENVIRONMENT "PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/own-test-cache")

# Every registered test, of every directory, has a cache directory inside the
# build tree.
if(Python3_EXECUTABLE)
    add_test(NAME prism_test_cache_isolation_test
        COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/cache/check_test_caches.py"
            "${CMAKE_CTEST_COMMAND}" "${CMAKE_BINARY_DIR}" "$<CONFIG>")
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismRenderTests.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismParityFixtures.cmake")

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismScenePluginTests.cmake")

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismMemtexTests.cmake")

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismLoaderTests.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismSceneLoaderTests.cmake")

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismGpuTests.cmake")
# The Python package and its tests (docs/python.md).
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismPython.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismContractTests.cmake")

# The shipped binaries (the libraries, the Hydra plugin, the CLI, the Python modules) name no folder
# of the build machine: __FILE__ and debug information are trimmed (-ffile-prefix-map, /d1trimfile),
# PDB paths carry the file name only, and Linux run paths are $ORIGIN-relative. macOS binaries name
# the build tree in their run paths and in the debug map (the debug information stays in the object
# files); the wheel and the packages replace the run paths and strip those symbols, so the check reads
# each binary as they ship it (--macho). After PrismPython.cmake, so the Python modules exist.
if(Python3_EXECUTABLE AND (MSVC OR UNIX))
    set(_prism_path_roots "${CMAKE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}")
    if(MSVC)
        # Windows binaries have no run paths, so the dependency prefixes and the home folder are
        # checked too. On Linux the build tree's run paths name the dependency prefixes.
        list(APPEND _prism_path_roots "$ENV{USERPROFILE}" ${_prism_dep_roots_checked})
    endif()
    if(NOT PRISM_EMBED_BUILD_PATHS AND PRISM_DXC_EXECUTABLE)
        # Only a build that does not embed the configured DXC is checked for its folder: the Vulkan
        # SDK on Windows, the DXC's bin directory elsewhere (the folder above it can hold every
        # dependency, which the run paths name).
        if(MSVC)
            list(APPEND _prism_path_roots "$ENV{VULKAN_SDK}")
        else()
            get_filename_component(_prism_dxc_root "${PRISM_DXC_EXECUTABLE}" DIRECTORY)
            list(APPEND _prism_path_roots "${_prism_dxc_root}")
        endif()
    endif()
    set(_prism_path_binaries "")
    foreach(_target prism prism_usd PrismRT hdPrism hdPrismImaging prism_hydra_render _prism _prism_usd prism_python)
        if(TARGET ${_target})
            list(APPEND _prism_path_binaries $<TARGET_FILE:${_target}>)
        endif()
    endforeach()
    list(JOIN _prism_path_roots "\n" _prism_path_roots_text)
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/build_path_roots.txt" CONTENT "${_prism_path_roots_text}\n")
    set(_prism_path_check_options "")
    if(APPLE)
        set(_prism_path_check_options --macho)
    endif()
    add_test(NAME prism_binary_build_paths_test
        COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/check_build_paths.py"
            ${_prism_path_check_options} "${CMAKE_BINARY_DIR}/build_path_roots.txt" ${_prism_path_binaries})
    # The check itself, on made-up binaries: real paths found, longer names not.
    add_test(NAME prism_check_build_paths_test
        COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/packaging/check_build_paths_test.py")
endif()

# After the last add_test of this directory.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismTestCache.cmake")
prism_isolate_test_caches()
prism_pin_test_pixel_filter()
prism_clear_test_settings()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismTestLabels.cmake")

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismInstall.cmake")

# libraryDirs (macOS, Linux): the directories of the shared libraries the binaries link, which
# installed binaries do not name absolutely; prism_env.sh puts them on the library path and
# tools/package_macos.py looks their dependencies up there. ':'-separated.
set(PRISM_LIBRARY_DIRS_JSON "")
if(UNIX)
    prism_dependency_library_dirs(_prism_library_dirs PrismRT prism prism_usd hdPrism hdPrismImaging)
    if(PRISM_LINK_PYTHON_IN_EXECUTABLES AND Python3_LIBRARIES)
        foreach(_python_library IN LISTS Python3_LIBRARIES)
            get_filename_component(_python_library_dir "${_python_library}" DIRECTORY)
            list(APPEND _prism_library_dirs "${_python_library_dir}")
        endforeach()
    endif()
    list(REMOVE_DUPLICATES _prism_library_dirs)
    list(JOIN _prism_library_dirs ":" PRISM_LIBRARY_DIRS_JSON)
endif()
configure_file(cmake/PrismRuntime.json.in "${CMAKE_BINARY_DIR}/prism-runtime.json" @ONLY)

# Every target of this directory compiles with the internal include root.
prism_link_internal_headers("${CMAKE_CURRENT_SOURCE_DIR}")

# The CMake package (find_package(Prism CONFIG)); after every link above.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismPackage.cmake")

# The executables no package ships (tests and test tools) link with --no-as-needed, after any
# --as-needed in CMAKE_EXE_LINKER_FLAGS: GNU ld is very slow on --as-needed links that name
# many shared libraries they do not use, as the tests do with OpenUSD's whole library list.
# The command line keeps the flags it is given.
if(UNIX AND NOT APPLE)
    function(_prism_unshipped_executables_no_as_needed directory)
        get_property(_targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
        foreach(_target IN LISTS _targets)
            get_target_property(_type ${_target} TYPE)
            if(_type STREQUAL "EXECUTABLE" AND NOT _target STREQUAL "PrismRT")
                target_link_options(${_target} PRIVATE "LINKER:--no-as-needed")
            endif()
        endforeach()
        get_property(_subdirectories DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
        foreach(_subdirectory IN LISTS _subdirectories)
            _prism_unshipped_executables_no_as_needed("${_subdirectory}")
        endforeach()
    endfunction()
    _prism_unshipped_executables_no_as_needed("${CMAKE_CURRENT_SOURCE_DIR}")
endif()
