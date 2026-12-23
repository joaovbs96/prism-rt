# Dependency versions come from tools/deps.json, the single version list (see
# "How to upgrade a dependency" in docs/deployment.md). This module reads it,
# helps find versioned package directories, and checks that the packages CMake
# found are the versions the list names.

set(PRISM_DEPS_JSON "${CMAKE_CURRENT_LIST_DIR}/../tools/deps.json")
get_filename_component(PRISM_DEPS_JSON "${PRISM_DEPS_JSON}" ABSOLUTE)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PRISM_DEPS_JSON}")
file(READ "${PRISM_DEPS_JSON}" _prism_deps_json)

# PRISM_DEP_<COMPONENT>_VERSION for every component of deps.json.
foreach(_component openusd materialx opensubdiv onetbb embree oidn vk_oidn mdl_sdk python vulkan_sdk openvdb)
    string(TOUPPER "${_component}" _upper)
    string(JSON PRISM_DEP_${_upper}_VERSION GET "${_prism_deps_json}" ${_component} version)
endforeach()
# The image libraries (image_deps.packages, tools/build_image_deps_linux.sh): PRISM_DEP_<NAME>_VERSION
# of each, its name upper-cased with dashes as underscores (OPENIMAGEIO, OPENCOLORIO, KTX, ZSTD, ...).
string(JSON _prism_image_count LENGTH "${_prism_deps_json}" image_deps packages)
math(EXPR _prism_image_last "${_prism_image_count} - 1")
foreach(_index RANGE ${_prism_image_last})
    string(JSON _name GET "${_prism_deps_json}" image_deps packages ${_index} name)
    string(JSON _version GET "${_prism_deps_json}" image_deps packages ${_index} version)
    string(TOUPPER "${_name}" _upper)
    string(REPLACE "-" "_" _upper "${_upper}")
    set(PRISM_DEP_${_upper}_VERSION "${_version}")
endforeach()
# PRISM_HARD_<COMPONENT>, PRISM_RELAXED_<COMPONENT> and PRISM_TESTED_<COMPONENT>
# (deps.json "minimums"): the oldest version of each dependency that builds
# (configure fails below it), the older one accepted with
# PRISM_STRICT_DEPENDENCY_VERSIONS=OFF, and the oldest one the project is tested
# with (configure warns below it). A dependency without a hard (relaxed)
# minimum has none set.
string(JSON _prism_minimums_count LENGTH "${_prism_deps_json}" minimums)
math(EXPR _prism_minimums_last "${_prism_minimums_count} - 1")
foreach(_index RANGE ${_prism_minimums_last})
    string(JSON _name MEMBER "${_prism_deps_json}" minimums ${_index})
    if(NOT _name MATCHES "^_")
        string(TOUPPER "${_name}" _upper)
        foreach(_kind hard relaxed tested)
            string(JSON _version ERROR_VARIABLE _error GET "${_prism_deps_json}" minimums ${_name} ${_kind})
            if(_error STREQUAL "NOTFOUND" OR NOT _error)
                string(TOUPPER "${_kind}" _kind_upper)
                set(PRISM_${_kind_upper}_${_upper} "${_version}")
            endif()
        endforeach()
    endif()
endforeach()
# The MaterialX data libraries the repairs' probes check: the digest of their
# files with carriage returns removed (MaterialXLibraryDigest's text digest).
string(JSON PRISM_DEP_MATERIALX_LIBRARY_DIGEST GET "${_prism_deps_json}" materialx library_digest)

# Strict on Windows, whose CI and local stacks are built from deps.json. Other
# platforms (the macOS/Metal build) may use system packages, so they only warn.
if(WIN32)
    set(_prism_strict_default ON)
else()
    set(_prism_strict_default OFF)
endif()
option(PRISM_STRICT_DEPENDENCY_VERSIONS
    "Fail the configure when a dependency's version differs from tools/deps.json (OFF: warn)"
    ${_prism_strict_default})

# <out> = the short hash of the MDL SDK source changes in <directory> (every
# mdl-sdk-<version>-*.patch, sorted), "" without any. PrismRT builds the SDK as
# released; earlier builds copied their changes to <prefix>/patches, which
# the configure reports.
function(prism_mdl_patch_hash out directory)
    set(${out} "" PARENT_SCOPE)
    file(GLOB _patches "${directory}/mdl-sdk-${PRISM_DEP_MDL_SDK_VERSION}-*.patch")
    if(NOT _patches)
        return()
    endif()
    list(SORT _patches)
    set(_all "")
    foreach(_patch IN LISTS _patches)
        get_filename_component(_name "${_patch}" NAME)
        file(READ "${_patch}" _text)
        string(REPLACE "\r\n" "\n" _text "${_text}")
        string(APPEND _all "tools/ci/patches/${_name}\n${_text}\n")
    endforeach()
    string(SHA256 _hash "${_all}")
    string(SUBSTRING "${_hash}" 0 8 _hash)
    set(${out} "${_hash}" PARENT_SCOPE)
endfunction()

# <out> = the lib/cmake/embree-<version> directory under <root>: the one
# deps.json names when present, else the newest.
function(prism_find_embree_dir out root)
    set(_dir "${root}/lib/cmake/embree-${PRISM_DEP_EMBREE_VERSION}")
    if(NOT EXISTS "${_dir}")
        file(GLOB _dirs LIST_DIRECTORIES true "${root}/lib/cmake/embree-*")
        set(_dir "")
        if(_dirs)
            list(SORT _dirs COMPARE NATURAL ORDER DESCENDING)
            list(GET _dirs 0 _dir)
        endif()
    endif()
    set(${out} "${_dir}" PARENT_SCOPE)
endfunction()

# True when one dotted version is a component-wise prefix of the other
# ("2022.2" matches "2022.2.0"; "26.05" does not match "26.08").
function(_prism_versions_compatible out found expected)
    string(REPLACE "." ";" _a "${found}")
    string(REPLACE "." ";" _b "${expected}")
    list(LENGTH _a _na)
    list(LENGTH _b _nb)
    if(_na LESS _nb)
        set(_n ${_na})
    else()
        set(_n ${_nb})
    endif()
    set(_ok TRUE)
    if(_n EQUAL 0)
        set(_ok FALSE)
    else()
        math(EXPR _last "${_n} - 1")
        foreach(_i RANGE ${_last})
            list(GET _a ${_i} _x)
            list(GET _b ${_i} _y)
            # Numeric comparison, so "08" equals "8".
            if(NOT _x EQUAL _y)
                set(_ok FALSE)
            endif()
        endforeach()
    endif()
    set(${out} ${_ok} PARENT_SCOPE)
endfunction()

# Checks the version found of a dependency against its minimums
# (PRISM_HARD_<key>, PRISM_TESTED_<key>). <key> is the upper-case deps.json
# name. Older than the hard minimum fails the configure, older than the tested
# one only warns. An unknown version passes: the other checks and the compiler
# report the rest.
function(prism_require_minimum_version key name found)
    if(NOT found)
        message(STATUS "PrismRT: ${name} version unknown (tested minimum ${PRISM_TESTED_${key}})")
        return()
    endif()
    # "relaxed" (deps.json): an older minimum that PRISM_STRICT_DEPENDENCY_VERSIONS=OFF
    # accepts, for host stacks that ship older libraries (docs/deployment.md, Older
    # dependency stacks). The tested minimum still warns.
    set(_prism_hard "${PRISM_HARD_${key}}")
    if(NOT PRISM_STRICT_DEPENDENCY_VERSIONS AND DEFINED PRISM_RELAXED_${key})
        set(_prism_hard "${PRISM_RELAXED_${key}}")
    endif()
    if(_prism_hard AND found VERSION_LESS _prism_hard)
        set(_prism_relaxed_hint "")
        if(PRISM_STRICT_DEPENDENCY_VERSIONS AND DEFINED PRISM_RELAXED_${key} AND NOT found VERSION_LESS PRISM_RELAXED_${key})
            string(CONCAT _prism_relaxed_hint " Or pass -DPRISM_STRICT_DEPENDENCY_VERSIONS=OFF to accept ${name} down to "
                "${PRISM_RELAXED_${key}} (best effort, docs/deployment.md, Older dependency stacks).")
        endif()
        message(FATAL_ERROR "${name} ${found} is older than the oldest version PrismRT can build against, "
            "${_prism_hard} (tools/deps.json, \"minimums\"; docs/building.md, Minimum versions). "
            "Point the build at a newer ${name}.${_prism_relaxed_hint}")
    endif()
    if(found VERSION_LESS PRISM_TESTED_${key})
        message(WARNING "${name} ${found} is older than the oldest version PrismRT is tested with, "
            "${PRISM_TESTED_${key}} (tools/deps.json, \"minimums\"; docs/building.md, Minimum versions). "
            "It may build and render differently.")
    endif()
endfunction()
set(_prism_dependency_mismatches "")
function(prism_check_dependency_version name found expected)
    if(NOT found)
        message(STATUS "PrismRT: ${name} version unknown (tools/deps.json: ${expected})")
        return()
    endif()
    _prism_versions_compatible(_ok "${found}" "${expected}")
    if(_ok)
        message(STATUS "PrismRT: ${name} ${found}")
    else()
        set(_prism_dependency_mismatches
            "${_prism_dependency_mismatches}\n  ${name}: found ${found}, tools/deps.json says ${expected}"
            PARENT_SCOPE)
    endif()
endfunction()

# Call after the find_package calls.
macro(prism_check_dependency_versions)
    set(_prism_dependency_mismatches "")
    prism_require_minimum_version(MATERIALX MaterialX "${MaterialX_VERSION}")
    prism_require_minimum_version(OPENSUBDIV OpenSubdiv "${OpenSubdiv_VERSION}")
    # Classic TBB 2020.x (cmake/compat/classic-tbb) is below the oneTBB minimum: only the relaxed one accepts it.
    prism_require_minimum_version(ONETBB oneTBB "${TBB_VERSION}")
    prism_require_minimum_version(EMBREE Embree "${embree_VERSION}")
    prism_require_minimum_version(OPENIMAGEIO OpenImageIO "${OpenImageIO_VERSION}")
    prism_require_minimum_version(OPENEXR OpenEXR "${OpenEXR_VERSION}")
    prism_require_minimum_version(OPENCOLORIO OpenColorIO "${OpenColorIO_VERSION}")
    if(PRISM_ENABLE_OIDN)
        prism_require_minimum_version(OIDN "Open Image Denoise" "${OpenImageDenoise_VERSION}")
    endif()
    if(DEFINED PXR_MINOR_VERSION)
        if(PXR_PATCH_VERSION LESS 10)
            set(_prism_found_pxr "${PXR_MINOR_VERSION}.0${PXR_PATCH_VERSION}")
        else()
            set(_prism_found_pxr "${PXR_MINOR_VERSION}.${PXR_PATCH_VERSION}")
        endif()
        prism_require_minimum_version(OPENUSD OpenUSD "${_prism_found_pxr}")
        prism_check_dependency_version(OpenUSD "${_prism_found_pxr}" "${PRISM_DEP_OPENUSD_VERSION}")
    endif()
    prism_check_dependency_version(MaterialX "${MaterialX_VERSION}" "${PRISM_DEP_MATERIALX_VERSION}")
    prism_check_dependency_version(OpenSubdiv "${OpenSubdiv_VERSION}" "${PRISM_DEP_OPENSUBDIV_VERSION}")
    prism_check_dependency_version(oneTBB "${TBB_VERSION}" "${PRISM_DEP_ONETBB_VERSION}")
    prism_check_dependency_version(Embree "${embree_VERSION}" "${PRISM_DEP_EMBREE_VERSION}")
    prism_check_dependency_version(OpenImageIO "${OpenImageIO_VERSION}" "${PRISM_DEP_OPENIMAGEIO_VERSION}")
    if(PRISM_ENABLE_OIDN)
        prism_check_dependency_version("Open Image Denoise" "${OpenImageDenoise_VERSION}" "${PRISM_DEP_OIDN_VERSION}")
    endif()
    if(PRISM_ENABLE_VK_OIDN)
        prism_check_dependency_version(vk_oidn "${vk_oidn_VERSION}" "${PRISM_DEP_VK_OIDN_VERSION}")
    endif()
    prism_check_dependency_version(OpenColorIO "${OpenColorIO_VERSION}" "${PRISM_DEP_OPENCOLORIO_VERSION}")
    if(PRISM_ENABLE_OPENVDB)
        prism_check_dependency_version(OpenVDB "${OpenVDB_VERSION}" "${PRISM_DEP_OPENVDB_VERSION}")
    endif()
    if(Python3_VERSION_MAJOR)
        prism_check_dependency_version(Python
            "${Python3_VERSION_MAJOR}.${Python3_VERSION_MINOR}" "${PRISM_DEP_PYTHON_VERSION}")
    endif()
    if(MDL_SDK_DIR AND EXISTS "${MDL_SDK_DIR}/include/mi/neuraylib/version.h")
        file(STRINGS "${MDL_SDK_DIR}/include/mi/neuraylib/version.h" _prism_mdl_line
            REGEX "#define MI_NEURAYLIB_PRODUCT_VERSION_STRING")
        string(REGEX MATCH "\"([^\"]+)\"" _prism_mdl_match "${_prism_mdl_line}")
        prism_require_minimum_version(MDL_SDK "MDL SDK" "${CMAKE_MATCH_1}")
        prism_check_dependency_version("MDL SDK" "${CMAKE_MATCH_1}" "${PRISM_DEP_MDL_SDK_VERSION}")
        # Source changes the SDK was built with (<prefix>/patches) are reported.
        # The caches of code the SDK generates are keyed by the library a process
        # loads (prism::MdlSdk().identity), whichever SDK the build was configured with.
        prism_mdl_patch_hash(PRISM_MDL_SDK_PATCH_HASH "${MDL_SDK_DIR}/patches")
        if(PRISM_MDL_SDK_PATCH_HASH)
            message(STATUS "PrismRT: MDL SDK built with source changes (${MDL_SDK_DIR}/patches, -p${PRISM_MDL_SDK_PATCH_HASH})")
        endif()
    endif()
    if(_prism_dependency_mismatches)
        set(_prism_message "Dependency versions differ from tools/deps.json:${_prism_dependency_mismatches}\n"
            "Point the build at the stack deps.json names (tools/build_deps_local.ps1 builds it), "
            "or pass -DPRISM_STRICT_DEPENDENCY_VERSIONS=OFF to continue anyway.")
        if(PRISM_STRICT_DEPENDENCY_VERSIONS)
            message(FATAL_ERROR ${_prism_message})
        else()
            message(WARNING ${_prism_message})
        endif()
    endif()
endmacro()
