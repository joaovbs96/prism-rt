# Every source of the delegate's folder (the core's glob leaves out src/hydra/).
file(GLOB_RECURSE PRISM_HYDRA_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
# The plug-in's registrations (the renderer plugin and the scene index
# plugins) go into hdPrism only. The rest compiles once, into an object
# library that the plug-in and prism_hydra_scene_bridge_test both link.
set(PRISM_HYDRA_PLUGIN_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/plugin.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene_index_plugins.cpp")
# UsdImaging's colour-space adapters go into hdPrismImaging, which links only
# OpenUSD: UsdImaging loads them in every session that images a stage, with
# any renderer, so they must not bring the renderer's libraries with them.
set(PRISM_HYDRA_IMAGING_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/light_color_space_adapter.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/mtlx_color_space_adapter.cpp")
set(PRISM_HYDRA_SHARED_SOURCES ${PRISM_HYDRA_SOURCES})
list(REMOVE_ITEM PRISM_HYDRA_SHARED_SOURCES ${PRISM_HYDRA_PLUGIN_SOURCES} ${PRISM_HYDRA_IMAGING_SOURCES})
# Copies into the textures of a viewport that draws with HgiMetal: depth, and the Metal device's previews.
set(PRISM_HYDRA_HGI_METAL OFF)
if(PRISM_ENABLE_METAL AND TARGET hgiMetal)
    set(PRISM_HYDRA_HGI_METAL ON)
    set(_prism_hgi_metal_sources "${CMAKE_CURRENT_SOURCE_DIR}/metal_depth.mm"
        "${CMAKE_CURRENT_SOURCE_DIR}/metal_to_hgi.mm")
    list(APPEND PRISM_HYDRA_SHARED_SOURCES ${_prism_hgi_metal_sources})
    set_source_files_properties(${_prism_hgi_metal_sources} PROPERTIES
        LANGUAGE CXX COMPILE_FLAGS "-x objective-c++ -fobjc-arc")
endif()

add_library(prism_hydra_objects OBJECT ${PRISM_HYDRA_SHARED_SOURCES})
add_library(hdPrism SHARED ${PRISM_HYDRA_PLUGIN_SOURCES} $<TARGET_OBJECTS:prism_hydra_objects>)
set_target_properties(prism_hydra_objects PROPERTIES POSITION_INDEPENDENT_CODE ON)
foreach(_target prism_hydra_objects hdPrism)
    target_link_libraries(${_target} PRIVATE prism prism_usd hd hdx ${PXR_LIBRARIES} prism_internal_headers)
    target_include_directories(${_target} PRIVATE ${PXR_INCLUDE_DIRS} ${Python3_INCLUDE_DIRS})
    if(PRISM_HYDRA_HGI_METAL)
        target_link_libraries(${_target} PRIVATE hgiMetal)
        target_compile_definitions(${_target} PRIVATE PRISM_HAS_HGI_METAL=1)
    endif()
    if(MSVC)
        target_compile_options(${_target} PRIVATE "/Zc:preprocessor" "${PRISM_TRIM_SOURCE_PATH_OPTION}")
    endif()
endforeach()

add_library(hdPrismImaging SHARED ${PRISM_HYDRA_IMAGING_SOURCES})
# The adapters' headers (src/usd/light_color_space.h, mtlx_color_space.h) are
# header-only and include only OpenUSD.
target_link_libraries(hdPrismImaging PRIVATE usdImaging usdLux usd sdf hd tf prism_internal_headers)
target_include_directories(hdPrismImaging PRIVATE ${PXR_INCLUDE_DIRS} ${Python3_INCLUDE_DIRS})
if(MSVC)
    target_compile_options(hdPrismImaging PRIVATE "/Zc:preprocessor" "${PRISM_TRIM_SOURCE_PATH_OPTION}")
endif()

set(PRISM_HYDRA_PLUGIN_DIR "${CMAKE_BINARY_DIR}/hydra/plugin")
set(PRISM_HYDRA_RESOURCES_DIR "${CMAKE_BINARY_DIR}/hydra/resources")
set_target_properties(hdPrism hdPrismImaging PROPERTIES
    PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "$<1:${PRISM_HYDRA_PLUGIN_DIR}>"
    LIBRARY_OUTPUT_DIRECTORY "$<1:${PRISM_HYDRA_PLUGIN_DIR}>"
    ARCHIVE_OUTPUT_DIRECTORY "$<1:${PRISM_HYDRA_PLUGIN_DIR}>")
file(MAKE_DIRECTORY "${PRISM_HYDRA_RESOURCES_DIR}")
set(PRISM_HYDRA_LIBRARY_FILE "hdPrism${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(PRISM_HYDRA_IMAGING_LIBRARY_FILE "hdPrismImaging${CMAKE_SHARED_LIBRARY_SUFFIX}")
# One plugInfo.json lists both libraries. Plug tells plugins apart by their
# Root, so hdPrismImaging's entry has the plugin folder as its own.
configure_file(plugInfo.json.in "${PRISM_HYDRA_RESOURCES_DIR}/plugInfo.json" @ONLY)
