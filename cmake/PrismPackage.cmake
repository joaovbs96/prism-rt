# The installed CMake package of the SDK (docs/sdk.md): find_package(Prism CONFIG) gives the imported
# targets Prism::prism (the core) and, by component, Prism::prism_usd (usd), Prism::prism_io (io),
# Prism::prism_gltf (gltf) and Prism::prism_obj (obj). Their export sets are installed with the
# libraries (cmake/PrismInstall.cmake).
# Included at the end of the top-level CMakeLists.txt, once every target has its links.

include(CMakePackageConfigHelpers)
include(GNUInstallDirs)

set(PRISM_INSTALL_CMAKEDIR "${CMAKE_INSTALL_LIBDIR}/cmake/Prism" CACHE STRING
    "Where the CMake package (PrismConfig.cmake) is installed, relative to the prefix")

# The usage requirements `target` gives the build tree's targets are wrapped in $<BUILD_INTERFACE:>,
# so the installed interface carries none of them: the shared libraries' dependencies are private to
# them (the public headers use the standard library and PrismRT's own types; prism/usd.h also
# OpenUSD's), and the build's include directories and options are not installed. Kept: entries
# already limited to the build or the install, and the link items named after KEEP (a static
# library's own dependencies, which its users link).
function(_prism_build_only_usage target)
    cmake_parse_arguments(arg "" "" "KEEP" ${ARGN})
    foreach(property INTERFACE_LINK_LIBRARIES INTERFACE_INCLUDE_DIRECTORIES
                     INTERFACE_SYSTEM_INCLUDE_DIRECTORIES INTERFACE_COMPILE_DEFINITIONS
                     INTERFACE_COMPILE_OPTIONS INTERFACE_LINK_OPTIONS INTERFACE_LINK_DIRECTORIES
                     INTERFACE_SOURCES)
        get_target_property(values ${target} ${property})
        if(NOT values)
            continue()
        endif()
        set(result "")
        foreach(value IN LISTS values)
            string(REGEX REPLACE "^\\$<LINK_ONLY:(.*)>$" "\\1" item "${value}")
            if(item MATCHES "^\\$<(BUILD|INSTALL)_INTERFACE:" OR item IN_LIST arg_KEEP)
                list(APPEND result "${value}")
            elseif(value MATCHES "[<>]" AND NOT value MATCHES "^\\$<[A-Z_]+:[^<>;]*>$")
                # A nested generator expression could hold a ';' that the list split.
                message(FATAL_ERROR "${target} ${property}: cannot limit '${value}' to the build tree")
            else()
                list(APPEND result "$<BUILD_INTERFACE:${value}>")
            endif()
        endforeach()
        set_property(TARGET ${target} PROPERTY ${property} "${result}")
    endforeach()
endfunction()

# OpenUSD's library that prism/usd.h needs (its headers and those it reaches): usd, or usd_ms in a
# monolithic OpenUSD build.
if(TARGET usd_ms AND NOT TARGET usd)
    set(_prism_pxr_usd usd_ms)
else()
    set(_prism_pxr_usd usd)
endif()
# The static modules' own dependencies: their objects call these libraries, so their users link them
# too (the packages the component finds, PrismConfig.cmake.in).
set(_prism_io_links OpenImageIO::OpenImageIO MaterialXCore)
set(_prism_gltf_links embree OpenImageIO::OpenImageIO MaterialXCore MaterialXFormat)
set(_prism_obj_links embree OpenImageIO::OpenImageIO MaterialXCore MaterialXFormat)
target_link_libraries(prism_io PRIVATE ${_prism_io_links})
target_link_libraries(prism_gltf PRIVATE ${_prism_gltf_links})
target_link_libraries(prism_obj PRIVATE ${_prism_obj_links})
target_link_libraries(prism_usd INTERFACE "$<INSTALL_INTERFACE:${_prism_pxr_usd}>")

_prism_build_only_usage(prism)
_prism_build_only_usage(prism_usd KEEP prism)
_prism_build_only_usage(prism_io KEEP prism ${_prism_io_links})
_prism_build_only_usage(prism_gltf KEEP prism ${_prism_gltf_links})
_prism_build_only_usage(prism_obj KEEP prism ${_prism_obj_links})

# The package configuration directories the build found; PrismConfig.cmake holds the components'
# packages, and the ones those find, to them.
set(PRISM_PINNED_DEPENDENCIES "")
set(PRISM_PINNED_PREFIXES "")
set(_prism_prefixes "")
foreach(_prism_package IN ITEMS pxr OpenImageIO MaterialX embree TBB OpenSubdiv OpenColorIO OpenEXR Imath)
    if(${_prism_package}_DIR)
        file(TO_CMAKE_PATH "${${_prism_package}_DIR}" _prism_package_dir)
        string(APPEND PRISM_PINNED_DEPENDENCIES "set(_prism_pinned_${_prism_package} \"${_prism_package_dir}\")\n")
        # The install prefix a package directory (<prefix>/lib/cmake/<name>, or the prefix) stands for.
        if(_prism_package_dir MATCHES "^(.*)/(lib|lib64|share)(/[^/]+)?/cmake(/[^/]+)*$")
            list(APPEND _prism_prefixes "${CMAKE_MATCH_1}")
        else()
            list(APPEND _prism_prefixes "${_prism_package_dir}")
        endif()
    endif()
endforeach()
# The classic TBB config (cmake/compat/classic-tbb) finds nothing without its root.
if(PRISM_CLASSIC_TBB_ROOT)
    file(TO_CMAKE_PATH "${PRISM_CLASSIC_TBB_ROOT}" _prism_classic_tbb_root)
    string(APPEND PRISM_PINNED_DEPENDENCIES
        "if(NOT PRISM_CLASSIC_TBB_ROOT)\n    set(PRISM_CLASSIC_TBB_ROOT \"${_prism_classic_tbb_root}\")\nendif()\n")
endif()
# OpenUSD built with Python (its config tests for it): its package needs the build's Python, as a
# root (which FindPython honours for the Development lookup).
set(_prism_pxr_python FALSE)
if(pxr_DIR AND EXISTS "${pxr_DIR}/pxrConfig.cmake")
    file(READ "${pxr_DIR}/pxrConfig.cmake" _prism_pxr_config)
    if(_prism_pxr_config MATCHES "if\\((ON|TRUE|1|YES)\\)[ \n\t]*if *\\(NOT DEFINED Python3_EXECUTABLE\\)")
        set(_prism_pxr_python TRUE)
    endif()
endif()
if(_prism_pxr_python AND (Python3_ROOT_DIR OR Python3_EXECUTABLE))
    if(Python3_ROOT_DIR)
        set(_prism_python_root "${Python3_ROOT_DIR}")
    else()
        get_filename_component(_prism_python_root "${Python3_EXECUTABLE}" DIRECTORY)
        if(_prism_python_root MATCHES "^(.*)/(bin|Scripts)$")
            set(_prism_python_root "${CMAKE_MATCH_1}")
        endif()
    endif()
    file(TO_CMAKE_PATH "${_prism_python_root}" _prism_python_root)
    string(APPEND PRISM_PINNED_DEPENDENCIES "set(_prism_pinned_python_root \"${_prism_python_root}\")\n")
endif()
list(REMOVE_DUPLICATES _prism_prefixes)
foreach(_prism_prefix IN LISTS _prism_prefixes)
    string(APPEND PRISM_PINNED_PREFIXES "list(APPEND _prism_pinned_prefixes \"${_prism_prefix}\")\n")
endforeach()

# A release package carries the core and the usd component (the prism_sdk component, with the headers and
# import libraries, cmake/PrismInstall.cmake); PrismConfig.cmake reports the components it lacks as not found.
foreach(_prism_export IN ITEMS PrismTargets PrismUsdTargets PrismIoTargets PrismGltfTargets PrismObjTargets)
    set(_prism_export_component "")
    if(_prism_export MATCHES "^Prism(Usd)?Targets$")
        set(_prism_export_component COMPONENT prism_sdk)
    endif()
    install(EXPORT ${_prism_export} NAMESPACE Prism:: DESTINATION "${PRISM_INSTALL_CMAKEDIR}"
        ${_prism_export_component})
endforeach()
configure_package_config_file(cmake/PrismConfig.cmake.in "${CMAKE_BINARY_DIR}/package/PrismConfig.cmake"
    INSTALL_DESTINATION "${PRISM_INSTALL_CMAKEDIR}")
write_basic_package_version_file("${CMAKE_BINARY_DIR}/package/PrismConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}" COMPATIBILITY SameMajorVersion)
install(FILES "${CMAKE_BINARY_DIR}/package/PrismConfig.cmake" "${CMAKE_BINARY_DIR}/package/PrismConfigVersion.cmake"
    DESTINATION "${PRISM_INSTALL_CMAKEDIR}")
# A release package runs on other machines: its configuration names no directory of the build.
set(PRISM_PINNED_DEPENDENCIES "")
set(PRISM_PINNED_PREFIXES "")
configure_package_config_file(cmake/PrismConfig.cmake.in "${CMAKE_BINARY_DIR}/package/release/PrismConfig.cmake"
    INSTALL_DESTINATION "${PRISM_INSTALL_CMAKEDIR}")
install(FILES "${CMAKE_BINARY_DIR}/package/release/PrismConfig.cmake"
              "${CMAKE_BINARY_DIR}/package/PrismConfigVersion.cmake"
    DESTINATION "${PRISM_INSTALL_CMAKEDIR}" COMPONENT prism_sdk EXCLUDE_FROM_ALL)
