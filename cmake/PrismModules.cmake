# The modules around the core (prism_io, prism_usd, prism_gltf, prism_obj), the
# material preview resources, PrismRT::core and the PrismRT executable.
# Included from the top-level CMakeLists.txt, in its scope.

# Image writing (OpenImageIO). Static: it holds no state.
add_library(prism_io STATIC ${PRISM_IO_SOURCES})
target_link_libraries(prism_io PUBLIC prism OpenImageIO::OpenImageIO)

# USD: stage loading (src/usd/usd_stage_mesh.h), the material service over
# Hydra material data sources, render settings and products, the Vt adapters.
# Shared like the core: it holds process state that hdPrism and the CLI (and
# later Python) share, the material service's template and captured-material
# registries (src/usd/usd_module_state.cpp). Exports: PRISM_USD_API,
# PRISM_USD_INTERNAL_API.
# Default visibility, unlike the core: OpenUSD's value types (SdfAssetPath, ...)
# export their members but not their RTTI, so under -fvisibility=hidden this
# library's typeid of them differs from OpenUSD's and VtValue::IsHolding fails
# on macOS (texture inputs were silently dropped). MSVC ignores the preset.
add_library(prism_usd SHARED ${PRISM_USD_SOURCES})
set_target_properties(prism_usd PROPERTIES
    DEFINE_SYMBOL PRISM_BUILDING_USD)
target_include_directories(prism_usd PUBLIC ${PXR_INCLUDE_DIRS} ${Python3_INCLUDE_DIRS})
if(MSVC)
    target_compile_options(prism_usd PRIVATE "${PRISM_TRIM_SOURCE_PATH_OPTION}")
endif()
target_link_libraries(prism_usd PUBLIC prism ${PXR_LIBRARIES} PRIVATE prism_io)
# Packaged and resolver-served textures that OpenImageIO has no reader for (raw
# pixels a resolver plugin serves from memory, AVIF files) are read through
# OpenUSD's HioImage (src/material/materialx/hio_image.h,
# included by the USD module and everything that builds on it); an OpenUSD
# built without imaging has no hio and reads only image files.
option(PRISM_USD_HIO "Read textures that OpenImageIO has no reader for through OpenUSD's HioImage" ON)
if(PRISM_USD_HIO AND TARGET hio)
    target_compile_definitions(prism_usd PUBLIC PRISM_USD_HAVE_HIO=1)
endif()
# Record only the OpenUSD libraries it uses (ld64 and GNU ld record every
# library on the link line; the Windows linker drops unused imports): the
# imaging, GL and Python libraries otherwise load with it (and USD's Python
# module loader with them), and on Linux it needs X11 and OpenGL to load.
if(APPLE)
    target_link_options(prism_usd PRIVATE "LINKER:-dead_strip_dylibs")
elseif(UNIX)
    target_link_options(prism_usd PRIVATE "LINKER:--as-needed")
endif()

# glTF (tinygltf) and OBJ (tinyobjloader) scenes. Static: no state of their
# own; they reach the core's caches through its exports.
add_library(prism_gltf STATIC ${PRISM_GLTF_SOURCES})
target_include_directories(prism_gltf PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/external/tinygltf")
target_link_libraries(prism_gltf PUBLIC prism)
add_library(prism_obj STATIC ${PRISM_OBJ_SOURCES})
target_include_directories(prism_obj PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/external/tinyobj")
target_link_libraries(prism_obj PUBLIC prism)
# The static modules may be linked into shared libraries (prism_usd takes
# prism_io; the Python module will take them all).
set_target_properties(prism_io prism_gltf prism_obj PROPERTIES POSITION_INDEPENDENT_CODE ON)

# The shared libraries go beside every binary that loads them, so no PATH
# entry is needed: the build's RelWithDebInfo (CLI, most tests) and, with
# Hydra, hydra/plugin (hdPrism.dll and the Hydra tests).
if(WIN32 AND PRISM_BUILD_HYDRA)
    foreach(_prism_shared IN ITEMS prism prism_usd)
        add_custom_command(TARGET ${_prism_shared} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/hydra/plugin"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:${_prism_shared}>"
                "${CMAKE_BINARY_DIR}/hydra/plugin/"
            COMMENT "Copying ${_prism_shared}.dll beside hdPrism.dll")
    endforeach()
endif()

# The material preview's stage (resources/shaderball, the USD-WG
# StandardShaderBall; docs/material_preview.md) beside prism_usd, where
# prism::usd::MaterialPreviewScene() finds it without environment variables.
set(_prism_preview_root "${CMAKE_CURRENT_SOURCE_DIR}/resources/shaderball")
file(GLOB_RECURSE _prism_preview_files CONFIGURE_DEPENDS RELATIVE "${_prism_preview_root}" "${_prism_preview_root}/*")
list(REMOVE_ITEM _prism_preview_files ".gitattributes")
set(_prism_preview_commands "")
set(_prism_preview_dirs "")
foreach(_file IN LISTS _prism_preview_files)
    get_filename_component(_dir "${_file}" DIRECTORY)
    if(NOT _dir IN_LIST _prism_preview_dirs)
        list(APPEND _prism_preview_dirs "${_dir}")
        list(APPEND _prism_preview_commands COMMAND ${CMAKE_COMMAND} -E make_directory
            "$<TARGET_FILE_DIR:prism_usd>/resources/shaderball/${_dir}")
    endif()
    list(APPEND _prism_preview_commands COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${_prism_preview_root}/${_file}" "$<TARGET_FILE_DIR:prism_usd>/resources/shaderball/${_file}")
endforeach()
add_custom_target(prism_preview_resources ${_prism_preview_commands}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/material_preview.usda"
        "$<TARGET_FILE_DIR:prism_usd>/resources/material_preview.usda"
    COMMENT "Material preview scene beside prism_usd")
add_dependencies(prism_usd prism_preview_resources)

# PrismRT's own default dome texture (resources/default_dome), beside the core
# library, where prism::DefaultDomeTexture() finds it when USD's is missing.
add_custom_target(prism_default_dome_resources
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:prism>/resources/default_dome"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/default_dome/default_dome.hdr"
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/default_dome/LICENCE"
        "$<TARGET_FILE_DIR:prism>/resources/default_dome/"
    COMMENT "Default dome texture beside prism")
add_dependencies(prism prism_default_dome_resources)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismCoreWithoutUsd.cmake")
prism_check_core_without_usd(prism)

# Everything the front ends and tests use: the core and its modules. The
# glTF and OBJ modules link first: MaterialXRender (reached through USD)
# holds an older tinyobjloader, and a static library earlier on the link line
# would provide tinyobj's functions instead of ours (prism_obj_material_test).
add_library(prism_frontend INTERFACE)
target_link_libraries(prism_frontend INTERFACE prism_gltf prism_obj prism prism_io prism_usd)
add_library(PrismRT::core ALIAS prism_frontend)

# The command-line program (src/cli/cli_program.h), a static library: the
# PrismRT executable and the Python package's `prismrt` command run it.
add_library(prism_cli STATIC src/cli/cli_program.cpp src/cli/standalone_cli.cpp src/cli/cli_options.cpp
    src/cli/progress_printer.cpp src/cli/clear_cache.cpp src/cli/cache_commands.cpp src/cli/startup_banner.cpp
    src/cli/usd_messages.cpp)
target_link_libraries(prism_cli PUBLIC prism_gltf prism_obj prism prism_io prism_usd)
set_target_properties(prism_cli PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_executable(PrismRT src/cli/main.cpp)
target_link_libraries(PrismRT PRIVATE prism_cli)
# longPathAware manifest (docs/deployment.md, "Path length").
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismLongPaths.cmake")
prism_enable_long_paths(PrismRT)

if(PRISM_COPY_ASSETS)
    add_custom_target(copy_assets ALL
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_SOURCE_DIR}/assets"
            "$<TARGET_FILE_DIR:PrismRT>/assets"
        # The sample material in a folder of its own, as in an install: the viewer looks for it there.
        COMMAND ${CMAKE_COMMAND} -E make_directory
            "$<TARGET_FILE_DIR:PrismRT>/assets/materials/open_pbr_car_paint"
        COMMAND ${CMAKE_COMMAND} -E rename
            "$<TARGET_FILE_DIR:PrismRT>/assets/materials/open_pbr_car_paint.mtlx"
            "$<TARGET_FILE_DIR:PrismRT>/assets/materials/open_pbr_car_paint/open_pbr_car_paint.mtlx"
        COMMAND ${CMAKE_COMMAND} -E rm -rf "$<TARGET_FILE_DIR:PrismRT>/assets/logo"
        COMMAND ${CMAKE_COMMAND} -E rm -rf "$<TARGET_FILE_DIR:PrismRT>/assets/.gitignore"
        COMMENT "Copying runtime assets to executable directory...")
    add_dependencies(PrismRT copy_assets)
endif()
