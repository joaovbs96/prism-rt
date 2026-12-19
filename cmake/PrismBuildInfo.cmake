# The build information of the `prism` library (include/prism/version.h):
# prism_add_build_info(<target>) adds the generated source and the
# prism_build_info target that refreshes it at every build
# (cmake/PrismBuildInfoGenerate.cmake). Call it once the devices are decided
# and the dependencies are found.

function(prism_add_build_info target)
    find_package(Git QUIET)

    # The versions this build linked against (the same packages
    # prism_check_dependency_versions reads).
    set(_deps "")
    if(DEFINED PXR_MINOR_VERSION)
        if(PXR_PATCH_VERSION LESS 10)
            list(APPEND _deps "OpenUSD=${PXR_MINOR_VERSION}.0${PXR_PATCH_VERSION}")
        else()
            list(APPEND _deps "OpenUSD=${PXR_MINOR_VERSION}.${PXR_PATCH_VERSION}")
        endif()
    endif()
    if(MaterialX_VERSION)
        list(APPEND _deps "MaterialX=${MaterialX_VERSION}")
    endif()
    if(MDL_SDK_DIR AND EXISTS "${MDL_SDK_DIR}/include/mi/neuraylib/version.h")
        file(STRINGS "${MDL_SDK_DIR}/include/mi/neuraylib/version.h" _mdl_line
            REGEX "#define MI_NEURAYLIB_PRODUCT_VERSION_STRING")
        if(_mdl_line MATCHES "\"([^\"]+)\"")
            list(APPEND _deps "MDL SDK=${CMAKE_MATCH_1}")
        endif()
    endif()
    foreach(_entry IN ITEMS "OpenColorIO|OpenColorIO_VERSION" "OpenImageIO|OpenImageIO_VERSION"
            "Embree|embree_VERSION" "oneTBB|TBB_VERSION" "OpenSubdiv|OpenSubdiv_VERSION")
        string(REPLACE "|" ";" _entry "${_entry}")
        list(GET _entry 0 _name)
        list(GET _entry 1 _variable)
        if(${_variable})
            list(APPEND _deps "${_name}=${${_variable}}")
        endif()
    endforeach()
    if(PRISM_ENABLE_OIDN AND OpenImageDenoise_VERSION)
        list(APPEND _deps "OIDN=${OpenImageDenoise_VERSION}")
    endif()
    if(PRISM_ENABLE_SLX AND mxslc_VERSION)
        list(APPEND _deps "mxslc=${mxslc_VERSION}")
    endif()
    set(_deps_text "")
    foreach(_dep IN LISTS _deps)
        string(APPEND _deps_text "${_dep};")
    endforeach()

    set(_devices cpu)
    if(PRISM_ENABLE_VULKAN)
        list(APPEND _devices vulkan)
    endif()
    if(PRISM_ENABLE_METAL)
        list(APPEND _devices metal)
    endif()
    string(REPLACE ";" "," _devices "${_devices}")

    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        set(_compiler_name GCC)
    else()
        set(_compiler_name "${CMAKE_CXX_COMPILER_ID}")
    endif()
    string(TOLOWER "${CMAKE_SYSTEM_NAME}" _platform)
    if(_platform STREQUAL "darwin")
        set(_platform macos)
    endif()
    string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" _arch)
    if(_arch MATCHES "^(amd64|x86_64|x64)$")
        set(_arch x64)
    elseif(_arch MATCHES "^(arm64|aarch64)$")
        set(_arch arm64)
    endif()

    set(_output "${CMAKE_CURRENT_BINARY_DIR}/generated/prism_build_info.cpp")
    add_custom_target(prism_build_info
        COMMAND "${CMAKE_COMMAND}"
            "-DOUTPUT=${_output}"
            "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}"
            "-DVERSION=${PRISM_VERSION_STRING}"
            "-DBUILD_TYPE=$<CONFIG>"
            "-DCOMPILER=${_compiler_name} ${CMAKE_CXX_COMPILER_VERSION}"
            "-DPLATFORM=${_platform}"
            "-DARCHITECTURE=${_arch}"
            "-DDEVICES=${_devices}"
            "-DDEPENDENCIES=${_deps_text}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismBuildInfoGenerate.cmake"
        BYPRODUCTS "${_output}"
        COMMENT "Build information"
        VERBATIM)
    add_dependencies(${target} prism_build_info)
    target_sources(${target} PRIVATE "${_output}")
    set_source_files_properties("${_output}" PROPERTIES GENERATED TRUE)
endfunction()
