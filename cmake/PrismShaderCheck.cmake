# The build's GPU shader check (tools/shader_check/shader_check.cpp): every
# static HLSL entry point and variant the GPU devices compile at run time,
# compiled with DXC as part of the build; a shader that does not compile
# fails the build. It runs again only when a shader, the tool or the core
# library changed, and then compiles only the variants whose source changed
# (the record in its work directory). Included from the top-level
# CMakeLists.txt after the core library.

option(PRISM_CHECK_SHADERS "Compile every GPU shader variant with DXC during the build" ON)

if(PRISM_CHECK_SHADERS AND (PRISM_ENABLE_VULKAN OR PRISM_ENABLE_METAL) AND PRISM_DXC_EXECUTABLE)
    add_executable(prism_shader_check tools/shader_check/shader_check.cpp)
    target_link_libraries(prism_shader_check PRIVATE PrismRT::core TBB::tbb)
    if(PRISM_ENABLE_VULKAN)
        target_compile_definitions(prism_shader_check PRIVATE PRISM_HAS_VULKAN=1)
    endif()
    # The directories of the core library's runtime DLLs (Windows has no
    # rpath): the build runs the tool before any environment script.
    set(_prism_shader_check_dirs "$<TARGET_FILE_DIR:prism>")
    # The image libraries' bin directory when no PRISM_IMAGE_DEPS_BIN names it.
    set(_prism_shader_check_image_bin "")
    if(OpenImageIO_DIR)
        get_filename_component(_prism_shader_check_image_bin "${OpenImageIO_DIR}/../../../bin" ABSOLUTE)
    endif()
    foreach(_dir IN ITEMS "${PRISM_IMAGE_DEPS_BIN}" "${_prism_shader_check_image_bin}" "${PRISM_TBB_REDIST}"
            "${PRISM_EMBREE_RUNTIME_DIR}" "${PRISM_EMBREE_BUILD_RUNTIME}" "${PRISM_OIDN_RUNTIME}"
            "${PRISM_OPENVDB_RUNTIME}")
        if(_dir AND EXISTS "${_dir}")
            list(APPEND _prism_shader_check_dirs "${_dir}")
        endif()
    endforeach()
    if(NOT CMAKE_VERSION VERSION_LESS 3.27)
        # The directories of every imported DLL the tool links.
        list(APPEND _prism_shader_check_dirs "$<JOIN:$<TARGET_RUNTIME_DLL_DIRS:prism_shader_check>,|>")
    endif()
    list(JOIN _prism_shader_check_dirs "|" _prism_shader_check_path)
    set(_prism_shader_check_work "${CMAKE_BINARY_DIR}/shader_check/$<CONFIG>")
    set(_prism_shader_check_stamp "${_prism_shader_check_work}/checked.stamp")
    add_custom_command(OUTPUT "${_prism_shader_check_stamp}"
        COMMAND ${CMAKE_COMMAND} "-DTOOL=$<TARGET_FILE:prism_shader_check>" "-DWORK=${_prism_shader_check_work}"
            "-DSTAMP=${_prism_shader_check_stamp}" "-DDLL_DIRS=${_prism_shader_check_path}"
            "-DDXC=${PRISM_DXC_EXECUTABLE}" "-DSHADERS=${CMAKE_CURRENT_SOURCE_DIR}/shaders"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunShaderCheck.cmake"
        DEPENDS prism_shader_check "$<TARGET_FILE:prism>" ${PRISM_SHADER_FILES} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunShaderCheck.cmake"
        COMMENT "Compiling every GPU shader variant (prism_shader_check)"
        VERBATIM)
    add_custom_target(prism_shader_check_run ALL DEPENDS "${_prism_shader_check_stamp}")
endif()
