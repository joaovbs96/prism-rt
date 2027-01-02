# The core library `prism`: sources by folder glob, the embedded shaders, the
# Metal and Vulkan devices, the denoisers and the delay-loaded DLLs.
# Included from the top-level CMakeLists.txt, in its scope.

file(GLOB_RECURSE PRISM_CORE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
list(FILTER PRISM_CORE_SOURCES EXCLUDE REGEX "/src/cli/")
list(FILTER PRISM_CORE_SOURCES EXCLUDE REGEX "/hydra/")
# Device backends are added below when enabled.
list(FILTER PRISM_CORE_SOURCES EXCLUDE REGEX "/device/(vulkan|metal)/")
# The front-end modules around the core:
# USD (stage loading, the material service, render products), glTF, OBJ and
# image writing. The core library itself has no USD.
set(_prism_module_regex "/src/(usd|gltf|obj|io)/")
list(FILTER PRISM_CORE_SOURCES EXCLUDE REGEX "${_prism_module_regex}")
file(GLOB_RECURSE PRISM_USD_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/usd/*.cpp")
file(GLOB PRISM_GLTF_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/gltf/*.cpp")
file(GLOB PRISM_OBJ_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/obj/*.cpp")
file(GLOB PRISM_IO_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/io/*.cpp")

# GPU shader sources, embedded into the core library.
file(GLOB_RECURSE PRISM_SHADER_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/*")
# With OpenVDB also PNanoVDB.h, which the volume kernels include. It sizes its
# grid-type tables for 32 types and initializes 28; C zero-fills the rest, HLSL
# rejects it, so the kernels get a copy whose tables are sized by their initializers.
set(PRISM_PNANOVDB_HLSL "")
set(_prism_embedded_nanovdb "")
if(PRISM_ENABLE_OPENVDB)
    find_file(PRISM_PNANOVDB_HEADER nanovdb/PNanoVDB.h PATHS "${OpenVDB_DIR}/../../../include" NO_DEFAULT_PATH
        REQUIRED)
    file(READ "${PRISM_PNANOVDB_HEADER}" _prism_pnanovdb)
    string(REPLACE "[PNANOVDB_GRID_TYPE_CAP]" "[PNANOVDB_GRID_TYPE_END + 1]" _prism_pnanovdb "${_prism_pnanovdb}")
    set(PRISM_PNANOVDB_HLSL "${CMAKE_BINARY_DIR}/pnanovdb_hlsl")
    file(CONFIGURE OUTPUT "${PRISM_PNANOVDB_HLSL}/nanovdb/PNanoVDB.h" CONTENT "${_prism_pnanovdb}" @ONLY)
    set(_prism_embedded_nanovdb "${PRISM_PNANOVDB_HLSL}/nanovdb/PNanoVDB.h")
endif()
set(PRISM_EMBEDDED_SHADERS "${CMAKE_CURRENT_BINARY_DIR}/generated/prism_embedded_shaders.cpp")
add_custom_command(
    OUTPUT "${PRISM_EMBEDDED_SHADERS}"
    COMMAND ${CMAKE_COMMAND} -DROOT=${CMAKE_CURRENT_SOURCE_DIR}/shaders
            -DOUTPUT=${PRISM_EMBEDDED_SHADERS} -DEXTRA_ROOT=${PRISM_PNANOVDB_HLSL}
            -DHEADER=${CMAKE_CURRENT_SOURCE_DIR}/src/core/shader_text.h -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedShaders.cmake
    DEPENDS ${PRISM_SHADER_FILES} ${_prism_embedded_nanovdb} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedShaders.cmake"
    COMMENT "Embedding GPU shader sources")

# The core: renderer, scene, materials (MaterialX -> MDL), devices,
# integrator, colour, textures, denoisers. No USD (prism_core_without_usd_test).
# A shared library, so a process holds one copy of its state (the MDL SDK
# runtime, Embree/TBB, the caches) whichever front ends it loads: hdPrism, the
# CLI and the Python module link this one.
# Exports are explicit (include/prism/export.h: PRISM_API for the public API,
# src/core/internal_export.h: PRISM_INTERNAL_API for what front ends and tests
# still use); other symbols stay hidden on every platform.
add_library(prism SHARED ${PRISM_CORE_SOURCES} "${PRISM_EMBEDDED_SHADERS}")
# The native texture sampler repeats OpenImageIO's lookup operation for
# operation, so it is compiled with the floating-point contraction of a
# stock OpenImageIO build for the same target. On arm64, where every target
# has a fused multiply-add, Clang and GCC fuse a*b+c by default; the x86-64
# baseline has no FMA, so nothing is fused there and contraction stays off
# (MSVC contracts only with /fp:contract).
if(NOT MSVC)
    set(_prism_native_sampler_arch "${CMAKE_SYSTEM_PROCESSOR}")
    list(LENGTH CMAKE_OSX_ARCHITECTURES _prism_osx_arch_count)
    if(_prism_osx_arch_count EQUAL 1)
        set(_prism_native_sampler_arch "${CMAKE_OSX_ARCHITECTURES}")
    endif()
    if(_prism_native_sampler_arch MATCHES "^(arm64|aarch64|ARM64)$")
        set(_prism_native_sampler_contract "-ffp-contract=on")
    else()
        set(_prism_native_sampler_contract "-ffp-contract=off")
    endif()
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/texture/native_sampler.cpp"
        PROPERTIES COMPILE_OPTIONS "${_prism_native_sampler_contract}")
endif()
set_target_properties(prism PROPERTIES
    DEFINE_SYMBOL PRISM_BUILDING_CORE
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
if(PRISM_LTCG)  # checked with CheckIPOSupported in CMakeLists.txt
    # Optimised configurations only: Debug builds keep their fast links.
    set_target_properties(prism PROPERTIES
        INTERPROCEDURAL_OPTIMIZATION_RELEASE ON
        INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO ON)
    # The link generates the code and its debug information, in the build
    # tree: it takes the compiles' path maps too.
    if(PRISM_FILE_PREFIX_MAP_OPTIONS)
        target_link_options(prism PRIVATE ${PRISM_FILE_PREFIX_MAP_OPTIONS})
    endif()
endif()
# The public headers (include/prism: Renderer, Scene, the loader modules'
# entry points); std and PrismRT types only, except prism/usd.h.
target_include_directories(prism PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:include>")

# GPU devices compile their HLSL kernel with DXC at run time.
# Lookup order: PRISM_DXC (cache or environment; the same variable the library
# reads at run time), PRISM_DXC_EXECUTABLE (cache), the Vulkan SDK, the PATH.
if(PRISM_DXC)
    set(_prism_dxc_requested "${PRISM_DXC}")
elseif(NOT "$ENV{PRISM_DXC}" STREQUAL "")
    set(_prism_dxc_requested "$ENV{PRISM_DXC}")
endif()
if(_prism_dxc_requested)
    if(NOT EXISTS "${_prism_dxc_requested}")
        message(FATAL_ERROR "PRISM_DXC is set to '${_prism_dxc_requested}', which does not exist. "
                            "Point it at a dxc executable, or unset it to search the Vulkan SDK and the PATH.")
    endif()
    # An explicit PRISM_DXC also replaces a DXC cached by an earlier
    # configure.
    set(PRISM_DXC_EXECUTABLE "${_prism_dxc_requested}" CACHE FILEPATH "DXC compiler for the GPU devices" FORCE)
elseif(PRISM_DXC_EXECUTABLE AND NOT EXISTS "${PRISM_DXC_EXECUTABLE}")
    message(FATAL_ERROR "PRISM_DXC_EXECUTABLE is set to '${PRISM_DXC_EXECUTABLE}', which does not exist.")
endif()
if(NOT "$ENV{VULKAN_SDK}" STREQUAL "")
    find_program(PRISM_DXC_EXECUTABLE dxc PATHS "$ENV{VULKAN_SDK}/bin" "$ENV{VULKAN_SDK}/Bin"
        NO_DEFAULT_PATH DOC "DXC compiler for the GPU devices")
endif()
if(NOT PRISM_DXC_EXECUTABLE AND NOT CMAKE_VERSION VERSION_LESS 3.25)
    find_package(Vulkan QUIET OPTIONAL_COMPONENTS dxc)
    if(Vulkan_dxc_EXECUTABLE)
        set(PRISM_DXC_EXECUTABLE "${Vulkan_dxc_EXECUTABLE}" CACHE FILEPATH "DXC compiler for the GPU devices" FORCE)
    endif()
endif()
find_program(PRISM_DXC_EXECUTABLE dxc DOC "DXC compiler for the GPU devices")
# A development build falls back to the DXC it was configured with when PRISM_DXC is unset. A build
# for distribution (the wheels, the packages) sets PRISM_EMBED_BUILD_PATHS=OFF: the library then names
# no folder of the build machine, and the GPU devices run the DXC the package's environment names
# (PRISM_DXC_DEFAULT), else the one on the PATH.
option(PRISM_EMBED_BUILD_PATHS "Compile the configured DXC path into the library as its default" ON)
if(PRISM_DXC_EXECUTABLE)
    message(STATUS "PrismRT: DXC ${PRISM_DXC_EXECUTABLE}")
    # Its version, which a shader pack must name (src/device/gpu/shader_pack.cpp).
    execute_process(COMMAND "${PRISM_DXC_EXECUTABLE}" --version OUTPUT_VARIABLE _prism_dxc_version ERROR_QUIET)
    string(REGEX REPLACE "[^A-Za-z0-9._-]+" " " _prism_dxc_version "${_prism_dxc_version}")
    string(STRIP "${_prism_dxc_version}" _prism_dxc_version)
    get_filename_component(_prism_dxc_dir "${PRISM_DXC_EXECUTABLE}" DIRECTORY)
    file(GLOB _prism_dxc_library "${_prism_dxc_dir}/dxcompiler.dll" "${_prism_dxc_dir}/../lib/libdxcompiler.*")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PRISM_DXC_EXECUTABLE}" ${_prism_dxc_library})
    set_property(SOURCE src/device/gpu/shader_pack.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        "PRISM_DXC_VERSION=\"${_prism_dxc_version}\"")
    if(PRISM_EMBED_BUILD_PATHS)
        target_compile_definitions(prism PRIVATE PRISM_DXC_EXECUTABLE="${PRISM_DXC_EXECUTABLE}")
    endif()
endif()

# Metal device: DXIL from DXC, converted by Metal shader converter, and/or
# SPIR-V from DXC, translated to MSL by SPIRV-Cross.
if(APPLE)
    set(_prism_metal_default ON)
else()
    set(_prism_metal_default OFF)
endif()
option(PRISM_ENABLE_METAL "Build the Metal render device (macOS)" ${_prism_metal_default})
if(PRISM_ENABLE_METAL)
    # Both shader paths compile the kernel with DXC when a scene is prepared.
    if(NOT PRISM_DXC_EXECUTABLE)
        message(FATAL_ERROR "The Metal device needs DXC (PRISM_DXC_EXECUTABLE); or set PRISM_ENABLE_METAL=OFF.")
    endif()
    # The shader converter path, a source-build option (OFF by default; the
    # release packages and wheels are built without it). ON compiles the Metal
    # device against the headers of Apple's Metal shader converter in
    # PRISM_METAL_SHADER_CONVERTER_DIR, which must be given. The converter is
    # not linked: the Metal device loads the user's libmetalirconverter.dylib
    # when it is created (metal_device.mm). OFF builds contain no converter
    # code and look for none of its files.
    option(PRISM_METAL_SHADER_CONVERTER "Build the Metal device's Metal shader converter path (source builds)" OFF)
    if(PRISM_METAL_SHADER_CONVERTER)
        set(PRISM_METAL_SHADER_CONVERTER_DIR "" CACHE PATH "Metal shader converter root (include, lib)")
        if(NOT PRISM_METAL_SHADER_CONVERTER_DIR)
            message(FATAL_ERROR "PRISM_METAL_SHADER_CONVERTER needs PRISM_METAL_SHADER_CONVERTER_DIR, the folder "
                "with the converter's include and lib folders; or set PRISM_METAL_SHADER_CONVERTER=OFF.")
        endif()
        find_path(PRISM_METAL_IRCONVERTER_INCLUDE_DIR metal_irconverter/metal_irconverter.h
            PATHS "${PRISM_METAL_SHADER_CONVERTER_DIR}/include" NO_DEFAULT_PATH)
        if(NOT PRISM_METAL_IRCONVERTER_INCLUDE_DIR)
            message(FATAL_ERROR "PRISM_METAL_SHADER_CONVERTER: no Metal shader converter headers in "
                "${PRISM_METAL_SHADER_CONVERTER_DIR}/include; or set PRISM_METAL_SHADER_CONVERTER=OFF.")
        endif()
        find_library(PRISM_METAL_IRCONVERTER_LIBRARY metalirconverter
            PATHS "${PRISM_METAL_SHADER_CONVERTER_DIR}/lib" NO_DEFAULT_PATH)
    endif()
    set(_prism_metal_sources "${CMAKE_CURRENT_SOURCE_DIR}/src/device/metal/metal_device.mm"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/device/metal/metal_preview_filter.mm"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/device/metal/metal_card_preview.mm"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/selftest/metal_info.mm")
    # The Metal device's denoiser: OIDN's Metal device on the render queue
    # (docs/denoising.md). Built with any OIDN; an OIDN built without
    # OIDN_DEVICE_METAL makes it fall back to OIDN's CPU device at run time
    # (tools/ci/build_oidn_macos.sh builds OIDN with both devices).
    if(PRISM_ENABLE_OIDN)
        list(APPEND _prism_metal_sources "${CMAKE_CURRENT_SOURCE_DIR}/src/device/metal/metal_denoiser.mm")
        target_compile_definitions(prism PRIVATE PRISM_HAS_METAL_OIDN=1)
    endif()
    set_source_files_properties(${_prism_metal_sources} PROPERTIES
        LANGUAGE CXX COMPILE_FLAGS "-x objective-c++ -fobjc-arc")
    target_sources(prism PRIVATE ${_prism_metal_sources})
    if(PRISM_METAL_SHADER_CONVERTER)
        target_include_directories(prism PRIVATE "${PRISM_METAL_IRCONVERTER_INCLUDE_DIR}")
        target_compile_definitions(prism PRIVATE PRISM_HAS_METAL_IRCONVERTER=1)
    endif()
    target_compile_definitions(prism PRIVATE PRISM_HAS_METAL=1)
    target_link_libraries(prism PUBLIC "-framework Metal" "-framework Foundation")
    # SPIRV-Cross (stock KhronosGroup SPIRV-Cross, tools/deps.json spirv_cross;
    # static spirv-cross-core, -glsl and -msl): the Metal device's SPIRV-Cross
    # shader path, DXC's SPIR-V translated to MSL that Metal compiles from
    # source (src/device/metal/metal_spirv_cross.cpp), selected at run time
    # with PRISM_METAL_SHADER_PATH=spirv-cross. Found as its CMake packages
    # under PRISM_SPIRV_CROSS_ROOT (tools/build_spirv_cross_macos.sh's prefix),
    # else as the Vulkan SDK's static libraries (VULKAN_SDK).
    set(PRISM_SPIRV_CROSS_ROOT "" CACHE PATH "SPIRV-Cross install prefix (lib, include, share)")
    set(_prism_spvc_targets "")
    find_package(spirv_cross_core CONFIG QUIET HINTS "${PRISM_SPIRV_CROSS_ROOT}")
    find_package(spirv_cross_glsl CONFIG QUIET HINTS "${PRISM_SPIRV_CROSS_ROOT}")
    find_package(spirv_cross_msl CONFIG QUIET HINTS "${PRISM_SPIRV_CROSS_ROOT}")
    # The sources include <spirv_cross/...>; the stock packages' targets carry
    # include/spirv_cross itself, so the prefix's include directory is added.
    find_path(PRISM_SPIRV_CROSS_INCLUDE_DIR spirv_cross/spirv_msl.hpp
        HINTS "${PRISM_SPIRV_CROSS_ROOT}/include" "$ENV{VULKAN_SDK}/include")
    if(TARGET spirv-cross-msl AND TARGET spirv-cross-glsl AND TARGET spirv-cross-core AND
       PRISM_SPIRV_CROSS_INCLUDE_DIR)
        set(_prism_spvc_targets spirv-cross-msl spirv-cross-glsl spirv-cross-core)
    else()
        foreach(_prism_spvc_lib msl glsl core)
            find_library(PRISM_SPIRV_CROSS_${_prism_spvc_lib}_LIBRARY
                NAMES spirv-cross-${_prism_spvc_lib}.a spirv-cross-${_prism_spvc_lib}
                HINTS "${PRISM_SPIRV_CROSS_ROOT}/lib" "$ENV{VULKAN_SDK}/lib")
        endforeach()
        if(PRISM_SPIRV_CROSS_INCLUDE_DIR AND PRISM_SPIRV_CROSS_msl_LIBRARY AND PRISM_SPIRV_CROSS_glsl_LIBRARY AND
           PRISM_SPIRV_CROSS_core_LIBRARY)
            add_library(PrismSpirvCross INTERFACE IMPORTED)
            set_target_properties(PrismSpirvCross PROPERTIES
                INTERFACE_INCLUDE_DIRECTORIES "${PRISM_SPIRV_CROSS_INCLUDE_DIR}"
                INTERFACE_LINK_LIBRARIES "${PRISM_SPIRV_CROSS_msl_LIBRARY};${PRISM_SPIRV_CROSS_glsl_LIBRARY};${PRISM_SPIRV_CROSS_core_LIBRARY}")
            set(_prism_spvc_targets PrismSpirvCross)
        endif()
    endif()
    if(_prism_spvc_targets)
        set(_prism_spvc_default ON)
    else()
        set(_prism_spvc_default OFF)
    endif()
    option(PRISM_METAL_SPIRV_CROSS "Build the Metal device's SPIRV-Cross shader path" ${_prism_spvc_default})
    if(PRISM_METAL_SPIRV_CROSS)
        if(NOT _prism_spvc_targets)
            message(FATAL_ERROR "PRISM_METAL_SPIRV_CROSS needs SPIRV-Cross's core, glsl and msl libraries "
                "(PRISM_SPIRV_CROSS_ROOT or VULKAN_SDK); or set PRISM_METAL_SPIRV_CROSS=OFF.")
        endif()
        target_sources(prism PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/device/metal/metal_spirv_cross.cpp")
        target_link_libraries(prism PRIVATE ${_prism_spvc_targets})
        target_include_directories(prism SYSTEM PRIVATE "${PRISM_SPIRV_CROSS_INCLUDE_DIR}")
        target_compile_definitions(prism PRIVATE PRISM_HAS_METAL_SPIRV_CROSS=1)
        # The linked libraries' digest names the SPIRV-Cross build in the
        # Metal shader cache keys (metal_spirv_cross.cpp): its C API version
        # does not change with every release, and the Vulkan SDK fallback can
        # be any version. A changed library reconfigures.
        set(_prism_spvc_files "")
        if(_prism_spvc_targets STREQUAL "PrismSpirvCross")
            list(APPEND _prism_spvc_files "${PRISM_SPIRV_CROSS_msl_LIBRARY}" "${PRISM_SPIRV_CROSS_glsl_LIBRARY}"
                "${PRISM_SPIRV_CROSS_core_LIBRARY}")
        else()
            foreach(_prism_spvc_target IN LISTS _prism_spvc_targets)
                get_target_property(_prism_spvc_file ${_prism_spvc_target} IMPORTED_LOCATION)
                get_target_property(_prism_spvc_configs ${_prism_spvc_target} IMPORTED_CONFIGURATIONS)
                foreach(_prism_spvc_config IN LISTS _prism_spvc_configs)
                    if(NOT _prism_spvc_file)
                        get_target_property(_prism_spvc_file ${_prism_spvc_target}
                            IMPORTED_LOCATION_${_prism_spvc_config})
                    endif()
                endforeach()
                if(_prism_spvc_file)
                    list(APPEND _prism_spvc_files "${_prism_spvc_file}")
                endif()
            endforeach()
        endif()
        set(_prism_spvc_digests "")
        foreach(_prism_spvc_file IN LISTS _prism_spvc_files)
            file(SHA256 "${_prism_spvc_file}" _prism_spvc_digest)
            string(APPEND _prism_spvc_digests "${_prism_spvc_digest}")
        endforeach()
        string(SHA256 _prism_spvc_build_id "${_prism_spvc_digests}")
        string(SUBSTRING "${_prism_spvc_build_id}" 0 16 _prism_spvc_build_id)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_prism_spvc_files})
        set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/device/metal/metal_spirv_cross.cpp" APPEND PROPERTY
            COMPILE_DEFINITIONS "PRISM_SPIRV_CROSS_BUILD_ID=\"${_prism_spvc_build_id}\"")
    endif()
    if(NOT PRISM_METAL_SHADER_CONVERTER AND NOT PRISM_METAL_SPIRV_CROSS)
        message(FATAL_ERROR "The Metal device needs a shader path: SPIRV-Cross (PRISM_SPIRV_CROSS_ROOT or VULKAN_SDK) "
            "or Metal shader converter (PRISM_METAL_SHADER_CONVERTER); or set PRISM_ENABLE_METAL=OFF.")
    endif()
    if(PRISM_METAL_SHADER_CONVERTER AND PRISM_METAL_SPIRV_CROSS)
        message(STATUS "PrismRT: Metal shader paths: Metal shader converter and SPIRV-Cross")
    elseif(PRISM_METAL_SHADER_CONVERTER)
        message(STATUS "PrismRT: Metal shader paths: Metal shader converter only (no SPIRV-Cross)")
    else()
        message(STATUS "PrismRT: Metal shader paths: SPIRV-Cross only")
    endif()
    # A library found at configure time is loaded through prism's @rpath (the
    # rpaths of the image that calls dlopen) in the build tree; installed
    # binaries keep no absolute path and find it through
    # PRISM_METAL_IR_CONVERTER or Apple's installer location.
    if(PRISM_METAL_SHADER_CONVERTER AND PRISM_METAL_IRCONVERTER_LIBRARY)
        get_filename_component(_prism_msc_lib_dir "${PRISM_METAL_IRCONVERTER_LIBRARY}" DIRECTORY)
        set_property(TARGET prism APPEND PROPERTY BUILD_RPATH "${_prism_msc_lib_dir}")
    endif()
endif()

# Vulkan device: SPIR-V from DXC, ray queries.
# On macOS no driver exposes ray queries; the device then builds (as a
# compile check) and reports itself unavailable.
find_package(Vulkan QUIET)
if(Vulkan_FOUND AND PRISM_DXC_EXECUTABLE)
    set(_prism_vulkan_default ON)
else()
    set(_prism_vulkan_default OFF)
endif()
option(PRISM_ENABLE_VULKAN "Build the Vulkan render device" ${_prism_vulkan_default})
if(NOT PRISM_ENABLE_VULKAN AND NOT _prism_vulkan_default)
    if(NOT Vulkan_FOUND)
        message(STATUS "PrismRT: Vulkan not found: the Vulkan device is off")
    else()
        message(STATUS "PrismRT: no DXC found in PRISM_DXC, the Vulkan SDK or the PATH: "
                       "the Vulkan device is off")
    endif()
endif()
if(PRISM_ENABLE_VULKAN)
    find_package(Vulkan REQUIRED)
    prism_require_minimum_version(VULKAN_SDK "Vulkan SDK" "${Vulkan_VERSION}")
    if(MSVC)
        # FindVulkan only sets a configuration-less IMPORTED_LOCATION, which the
        # MSVC config mapping above does not fall back to.
        foreach(_config MINSIZEREL RELEASE DEBUG RELWITHDEBINFO)
            set_property(TARGET Vulkan::Vulkan PROPERTY IMPORTED_LOCATION_${_config} "${Vulkan_LIBRARY}")
        endforeach()
    endif()
    if(NOT PRISM_DXC_EXECUTABLE)
        message(FATAL_ERROR "The Vulkan device needs DXC, and none was found in PRISM_DXC, the Vulkan SDK "
                            "(VULKAN_SDK) or the PATH. Set PRISM_DXC to a dxc executable, or set PRISM_ENABLE_VULKAN=OFF.")
    endif()
    target_sources(prism PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_device.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_textures.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_stored_images.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_buffers.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_acceleration.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_dispatch.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_volumes.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_card_clock.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_dispatch_grid.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_program_pipeline.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_speculation.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_material_calls.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_shader_cache.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_compile_budget.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/link_unit_trimmer.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_cost_profile.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_preview_filter.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_card_preview.cpp"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/packed_shaders.cpp")
    target_compile_definitions(prism PRIVATE PRISM_HAS_VULKAN=1)
    if(WIN32)
        target_link_libraries(prism PUBLIC Vulkan::Vulkan)
    else()
        # No link-time dependency on the loader: the library opens it at the
        # first Vulkan device (src/device/vulkan/vulkan_api.h), so it loads and
        # renders on the CPU where no loader is installed.
        target_sources(prism PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_loader.cpp")
        target_compile_definitions(prism PRIVATE VK_NO_PROTOTYPES PRISM_VULKAN_RUNTIME_LOADER=1)
        target_link_libraries(prism PUBLIC Vulkan::Headers PRIVATE ${CMAKE_DL_LIBS})
    endif()
endif()
# vk_oidn (above): the denoiser. Its prefilter weights are read at run time
# from vk_oidn/ next to the prism module (or PRISM_VK_OIDN_WEIGHTS), so a
# package can ship them apart from the library; the build copies them beside
# every prism module it writes (the build's, and hdPrism's copy).
if(PRISM_ENABLE_VK_OIDN AND NOT PRISM_ENABLE_VULKAN)
    message(STATUS "PrismRT: vk_oidn found, but the Vulkan device is off: no GPU denoiser")
elseif(PRISM_ENABLE_VK_OIDN)
    set(PRISM_VK_OIDN_PREFILTER_WEIGHTS "")
    foreach(_model IN ITEMS rt_alb rt_alb_large rt_nrm rt_nrm_large)
        set(_file "${PRISM_VK_OIDN_ROOT}/prefilter/${_model}.vkoidnw")
        if(NOT EXISTS "${_file}")
            message(FATAL_ERROR "vk_oidn's prefilter weights are missing (${_file}): install vk_oidn with "
                                "tools/ci/fetch_vk_oidn.ps1, or set PRISM_ENABLE_VK_OIDN=OFF")
        endif()
        list(APPEND PRISM_VK_OIDN_PREFILTER_WEIGHTS "${_file}")
    endforeach()
    set(_prism_weights_copies
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:prism>/vk_oidn"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${PRISM_VK_OIDN_PREFILTER_WEIGHTS}
                "$<TARGET_FILE_DIR:prism>/vk_oidn/")
    if(WIN32 AND PRISM_BUILD_HYDRA)
        list(APPEND _prism_weights_copies
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/hydra/plugin/vk_oidn"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${PRISM_VK_OIDN_PREFILTER_WEIGHTS}
                    "${CMAKE_BINARY_DIR}/hydra/plugin/vk_oidn/")
    endif()
    add_custom_command(TARGET prism POST_BUILD ${_prism_weights_copies}
        COMMENT "Copying vk_oidn's prefilter weights beside the prism module")
    target_sources(prism PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/device/vulkan/vulkan_denoiser.cpp")
    target_compile_definitions(prism PRIVATE PRISM_HAS_VK_OIDN=1)
    target_link_libraries(prism PRIVATE vk_oidn::vk_oidn)
endif()
if(MDL_SDK_DIR)
    target_include_directories(prism PUBLIC "${MDL_SDK_DIR}/include")
endif()
# The MaterialX libraries and the MDL SDK the MaterialX repairs' probes check
# (tools/deps.json): a run with others warns once.
set_property(SOURCE src/material/materialx/mdl_generator.cpp APPEND PROPERTY COMPILE_DEFINITIONS
    "PRISM_MATERIALX_LIBRARY_PIN=\"${PRISM_DEP_MATERIALX_LIBRARY_DIGEST}\""
    "PRISM_MATERIALX_PIN_VERSION=\"${PRISM_DEP_MATERIALX_VERSION}\"")
set_property(SOURCE src/material/mdl/context.cpp APPEND PROPERTY COMPILE_DEFINITIONS
    "PRISM_MDL_SDK_PIN_VERSION=\"${PRISM_DEP_MDL_SDK_VERSION}\"")
get_target_property(PRISM_TBB_INCLUDE_DIRS TBB::tbb INTERFACE_INCLUDE_DIRECTORIES)
target_include_directories(prism BEFORE PUBLIC ${PRISM_TBB_INCLUDE_DIRS})
target_link_libraries(prism PUBLIC
    OpenImageIO::OpenImageIO
    OpenColorIO::OpenColorIO
    embree
    TBB::tbb
    ${PRISM_OSD_CPU_TARGET}
    MaterialXCore
    MaterialXFormat
    MaterialXGenShader
    MaterialXGenMdl)
target_link_libraries(prism PRIVATE zstd::libzstd OpenEXR::OpenEXRCore)
# std::call_once and std::thread (CMakeLists.txt, THREADS_PREFER_PTHREAD_FLAG).
target_link_libraries(prism PRIVATE Threads::Threads)
if(PRISM_ENABLE_KTX)
    # KTX2 textures (src/texture/ktx2_image.cpp).
    target_link_libraries(prism PRIVATE KTX::ktx)
    set_property(SOURCE src/texture/ktx2_image.cpp APPEND PROPERTY COMPILE_DEFINITIONS PRISM_HAS_KTX=1)
endif()
# src/core/tbbmalloc_import.cpp: tbbmalloc loaded with prism.dll spares tbb12 a
# signature check of it at every process start (Windows).
if(WIN32 AND TARGET TBB::tbbmalloc)
    target_link_libraries(prism PRIVATE TBB::tbbmalloc)
    if(MSVC)
        # Unreferenced data is dropped by /OPT:REF, and the import with it.
        target_link_options(prism PRIVATE /INCLUDE:g_prismTbbmallocImport)
    endif()
endif()
if(MSVC)
    target_compile_options(prism PUBLIC "/Zc:preprocessor")
endif()
if(PRISM_ENABLE_OIDN)
    if(APPLE)
        # Weak: the process starts without OIDN (a package that ships it
        # separately) and its symbols are then null; the denoiser checks for
        # them before its first call (src/device/denoiser.cpp). Private, so
        # what links prism does not load OIDN itself.
        target_link_libraries(prism PRIVATE "$<LINK_LIBRARY:WEAK_LIBRARY,OpenImageDenoise>")
    else()
        target_link_libraries(prism PUBLIC OpenImageDenoise)
    endif()
    target_compile_definitions(prism PUBLIC PRISM_HAS_OIDN=1)
endif()
if(PRISM_ENABLE_OPENVDB)
    # Volume grids: OpenVDB reads .vdb files (src/scene/volume_grid.cpp), the CPU backend samples
    # them through PNanoVDB (shaders/integrator/volume_grid.h). Every source sees PRISM_HAS_OPENVDB,
    # as the integrator's state differs with it. NanoVDB's C++ headers need the options of
    # prism_openvdb, given to the one source that includes them.
    target_link_libraries(prism PRIVATE OpenVDB::openvdb)
    target_compile_definitions(prism PRIVATE PRISM_HAS_OPENVDB=1)
    set_property(SOURCE src/scene/volume_grid.cpp APPEND PROPERTY COMPILE_DEFINITIONS NANOVDB_USE_OPENVDB)
    if(MSVC)
        set_property(SOURCE src/scene/volume_grid.cpp APPEND PROPERTY COMPILE_OPTIONS /Zc:__cplusplus)
    endif()
endif()
# Delay-loaded: the Vulkan loader and OIDN load at their first use, not at
# process start (src/core/delay_load.h; callers check delay_load::Load first).
if(MSVC)
    set(_prism_delay_loaded "")
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _prism_delay_loaded "vulkan-1.dll")
    endif()
    if(PRISM_ENABLE_OIDN)
        get_target_property(_prism_oidn_location OpenImageDenoise IMPORTED_LOCATION_RELEASE)
        if(_prism_oidn_location)
            get_filename_component(_prism_oidn_name "${_prism_oidn_location}" NAME)
            list(APPEND _prism_delay_loaded "${_prism_oidn_name}")
        endif()
    endif()
    if(_prism_delay_loaded)
        foreach(_dll IN LISTS _prism_delay_loaded)
            target_link_options(prism PRIVATE "/DELAYLOAD:${_dll}")
        endforeach()
        target_link_libraries(prism PRIVATE delayimp)
        target_compile_definitions(prism PRIVATE PRISM_DELAY_LOAD=1)
    endif()
endif()

# Version and build information (include/prism/version.h).
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismBuildInfo.cmake")
prism_add_build_info(prism)
