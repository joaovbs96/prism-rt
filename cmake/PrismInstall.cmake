# Install rules: executables, libraries, the SDK headers, the material
# preview, scripts, assets and the Hydra plugin.
# Included from the top-level CMakeLists.txt, in its scope.

include(GNUInstallDirs)
install(TARGETS PrismRT RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
# The shared core and USD module: DLLs beside PrismRT.exe (bin, which is also
# on hdPrism.dll's PATH in the package), shared objects in lib.
# Each library is in an export set of its own, one per component of the CMake
# package (cmake/PrismPackage.cmake): Prism::prism, Prism::prism_usd, and the
# static modules Prism::prism_io, Prism::prism_gltf and Prism::prism_obj.
set(_prism_sdk_libraries prism prism_usd prism_io prism_gltf prism_obj)
set(_prism_sdk_exports PrismTargets PrismUsdTargets PrismIoTargets PrismGltfTargets PrismObjTargets)
# The prism_sdk component is what a release package adds to its own runtime files: the headers, the
# import libraries of the two shared libraries and their CMake package files. The libraries themselves
# (RUNTIME and LIBRARY) are not in it, because a package carries its own, relinked copies.
foreach(_prism_library _prism_export IN ZIP_LISTS _prism_sdk_libraries _prism_sdk_exports)
    set(_prism_archive_component "")
    if(_prism_library MATCHES "^prism(_usd)?$")
        set(_prism_archive_component COMPONENT prism_sdk)
    endif()
    install(TARGETS ${_prism_library} EXPORT ${_prism_export}
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" ${_prism_archive_component})
endforeach()
# vk_oidn's prefilter weights beside the installed prism module, where the
# Vulkan denoiser reads them (vk_oidn/).
if(PRISM_VK_OIDN_PREFILTER_WEIGHTS)
    if(WIN32)
        set(_prism_vk_oidn_install_dir "${CMAKE_INSTALL_BINDIR}/vk_oidn")
    else()
        set(_prism_vk_oidn_install_dir "${CMAKE_INSTALL_LIBDIR}/vk_oidn")
    endif()
    install(FILES ${PRISM_VK_OIDN_PREFILTER_WEIGHTS} DESTINATION "${_prism_vk_oidn_install_dir}")
endif()
# The compiled Vulkan shaders (PRISM_SHADER_PACK) beside the installed prism
# module, where the Vulkan device reads them.
if(TARGET prism_shader_pack_run)
    if(WIN32)
        set(_prism_shader_pack_install_dir "${CMAKE_INSTALL_BINDIR}")
    else()
        set(_prism_shader_pack_install_dir "${CMAKE_INSTALL_LIBDIR}")
    endif()
    install(FILES "$<TARGET_FILE_DIR:prism>/prism_shaders.pack" DESTINATION "${_prism_shader_pack_install_dir}")
endif()
# The SDK headers (std-only except prism/usd.h); prism_sdk_consumer_test builds
# against this component alone.
install(DIRECTORY include/prism DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}" COMPONENT prism_headers)
install(DIRECTORY include/prism DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}" COMPONENT prism_sdk)
# The material preview's stage beside prism_usd (MaterialPreviewScene()).
if(WIN32)
    set(_prism_preview_destination "${CMAKE_INSTALL_BINDIR}/resources")
else()
    set(_prism_preview_destination "${CMAKE_INSTALL_LIBDIR}/resources")
endif()
install(DIRECTORY resources/shaderball DESTINATION "${_prism_preview_destination}"
    PATTERN ".gitattributes" EXCLUDE)
install(FILES resources/material_preview.usda DESTINATION "${_prism_preview_destination}")
# The default dome texture beside the core library (prism::DefaultDomeTexture()).
install(DIRECTORY resources/default_dome DESTINATION "${_prism_preview_destination}")
install(FILES prism_env.ps1 run_usdview.ps1 prism_env.sh
    DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(PROGRAMS run_usdview.sh DESTINATION "${CMAKE_INSTALL_BINDIR}")
# The runtime roots with paths relative to bin (cmake/PrismRelocateRuntime.cmake), for the actual prefix.
install(CODE "set(PRISM_RUNTIME_SOURCE \"${CMAKE_BINARY_DIR}/prism-runtime.json\")
set(PRISM_RUNTIME_BINDIR \"${CMAKE_INSTALL_BINDIR}\")
include(\"${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismRelocateRuntime.cmake\")")
# The licence, the copyright notice and the third-party notices travel with
# every install, not only with the packages and wheels.
install(FILES LICENSE NOTICE THIRD_PARTY_NOTICES.md
    DESTINATION "${CMAKE_INSTALL_DOCDIR}")
if(PRISM_INSTALL_ASSETS)
    foreach(_prism_asset_dir environment materials textures)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_prism_asset_dir}")
            install(DIRECTORY assets/${_prism_asset_dir}
                DESTINATION "${CMAKE_INSTALL_BINDIR}/assets")
        endif()
    endforeach()
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes")
    install(DIRECTORY assets/scenes/
        DESTINATION "${CMAKE_INSTALL_BINDIR}/assets/scenes"
        PATTERN "ShaderballCarPaint.usda" EXCLUDE)
    # The shader ball sample names the preview's files, which are under the
    # library directory except on Windows: it is installed with the path from
    # the installed scene to them.
    set(_prism_sample "${CMAKE_CURRENT_SOURCE_DIR}/assets/scenes/ShaderballCarPaint.usda")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_prism_sample}")
    file(RELATIVE_PATH _prism_sample_resources "/prefix/${CMAKE_INSTALL_BINDIR}/assets/scenes"
        "/prefix/${_prism_preview_destination}")
    file(READ "${_prism_sample}" _prism_sample_text)
    string(REPLACE "@../../resources/" "@${_prism_sample_resources}/" _prism_sample_text "${_prism_sample_text}")
    file(WRITE "${CMAKE_BINARY_DIR}/sample-scenes/ShaderballCarPaint.usda" "${_prism_sample_text}")
    install(FILES "${CMAKE_BINARY_DIR}/sample-scenes/ShaderballCarPaint.usda"
        DESTINATION "${CMAKE_INSTALL_BINDIR}/assets/scenes")
    # The larger samples beside them, when they are fetched.
    if(PRISM_LARGER_SAMPLES)
        install(DIRECTORY "${PRISM_SAMPLES_ROOT}/scenes/" DESTINATION "${CMAKE_INSTALL_BINDIR}/assets/scenes")
    endif()
    # The material of the shader ball sample, and the credits of the samples in one file.
    install(FILES assets/materials/open_pbr_car_paint.mtlx DESTINATION "${CMAKE_INSTALL_BINDIR}/assets/materials")
    set(_prism_credits "${CMAKE_CURRENT_SOURCE_DIR}/assets/ATTRIBUTION.md")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_prism_credits}")
    file(READ "${_prism_credits}" _prism_credits_text)
    if(PRISM_LARGER_SAMPLES)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PRISM_SAMPLES_ROOT}/ATTRIBUTION.md")
        file(READ "${PRISM_SAMPLES_ROOT}/ATTRIBUTION.md" _prism_larger_credits)
        string(REGEX REPLACE "^# [^\n]*" "\n## The prism-rt-samples repository" _prism_larger_credits "${_prism_larger_credits}")
        string(REPLACE "in this repository" "in that repository" _prism_larger_credits "${_prism_larger_credits}")
        string(APPEND _prism_credits_text "${_prism_larger_credits}")
    endif()
    file(WRITE "${CMAKE_BINARY_DIR}/sample-scenes/ATTRIBUTION.md" "${_prism_credits_text}")
    install(FILES "${CMAKE_BINARY_DIR}/sample-scenes/ATTRIBUTION.md" DESTINATION "${CMAKE_INSTALL_BINDIR}/assets")
endif()
if(PRISM_BUILD_HYDRA)
    # hdPrism and hdPrismImaging sit four levels below the library directory
    # that holds the prism libraries (lib/usd/plugins/prism/plugin).
    if(APPLE)
        set_property(TARGET hdPrism hdPrismImaging APPEND PROPERTY INSTALL_RPATH "@loader_path/../../../..")
    elseif(UNIX)
        set_property(TARGET hdPrism hdPrismImaging APPEND PROPERTY INSTALL_RPATH "$ORIGIN/../../../..")
    endif()
    install(TARGETS hdPrism hdPrismImaging
        RUNTIME DESTINATION "${CMAKE_INSTALL_LIBDIR}/usd/plugins/prism/plugin"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/usd/plugins/prism/plugin")
    install(FILES "${CMAKE_BINARY_DIR}/hydra/resources/plugInfo.json"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/usd/plugins/prism/resources")
    if(PRISM_INSTALL_USDVIEW_PLUGIN)
        install(DIRECTORY tools/usdview_plugins/prismUsdview/
            DESTINATION "${CMAKE_INSTALL_LIBDIR}/usd/plugins/prism/usdview_plugins/prismUsdview"
            PATTERN "__pycache__" EXCLUDE
            PATTERN "*.pyc" EXCLUDE)
    endif()
    # Houdini's render setting dialogs; HOUDINI_PATH names this folder.
    install(DIRECTORY tools/houdini_plugins/
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/usd/plugins/prism/houdini_plugins")
endif()

# $ORIGIN-relative RUNPATHs of the installed binaries (Linux).
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrismRelocatableInstall.cmake")
