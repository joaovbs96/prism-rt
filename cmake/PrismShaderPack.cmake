# The shader pack (tools/shader_pack/shader_pack.cpp): the SPIR-V of the
# Vulkan shaders that hold no material code and common scenes use, written
# beside the prism library, so that DXC does not run for them at run time.
# Off by default: a change to a shader compiles every one of them again; the
# packages and wheels of Windows and Linux are built with it. A
# device without a pack, or with one of other sources, compiles them itself.
# Included from the top-level CMakeLists.txt after the shader check.

option(PRISM_SHADER_PACK "Compile the common GPU shaders into prism_shaders.pack beside the library" OFF)
set(PRISM_SHADER_PACK_JOBS 0 CACHE STRING "DXC processes the shader pack runs at once (0: half the hardware threads)")

if(PRISM_SHADER_PACK AND NOT PRISM_CHECK_SHADERS)
    message(FATAL_ERROR "PRISM_SHADER_PACK needs PRISM_CHECK_SHADERS=ON")
endif()
if(PRISM_SHADER_PACK AND PRISM_ENABLE_VULKAN AND PRISM_DXC_EXECUTABLE)
    add_executable(prism_shader_pack tools/shader_pack/shader_pack.cpp)
    target_link_libraries(prism_shader_pack PRIVATE PrismRT::core TBB::tbb)
    set(_prism_pack_work "${CMAKE_BINARY_DIR}/shader_pack/$<CONFIG>")
    set(_prism_pack_file "$<TARGET_FILE_DIR:prism>/prism_shaders.pack")
    set(_prism_pack_copies "")
    if(WIN32 AND PRISM_BUILD_HYDRA)
        set(_prism_pack_copies COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_prism_pack_file}"
            "${CMAKE_BINARY_DIR}/hydra/plugin/prism_shaders.pack")
    endif()
    add_custom_command(OUTPUT "${_prism_pack_work}/pack.stamp"
        COMMAND ${CMAKE_COMMAND} "-DTOOL=$<TARGET_FILE:prism_shader_pack>" "-DWORK=${_prism_pack_work}"
            "-DOUTPUT=${_prism_pack_file}" "-DDLL_DIRS=${_prism_shader_check_path}"
            "-DDXC=${PRISM_DXC_EXECUTABLE}" "-DJOBS=${PRISM_SHADER_PACK_JOBS}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunShaderPack.cmake"
        ${_prism_pack_copies}
        COMMAND ${CMAKE_COMMAND} -E touch "${_prism_pack_work}/pack.stamp"
        DEPENDS prism_shader_pack "$<TARGET_FILE:prism>" "${PRISM_DXC_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunShaderPack.cmake"
        COMMENT "Compiling the common GPU shaders (prism_shader_pack)"
        VERBATIM)
    add_custom_target(prism_shader_pack_run ALL DEPENDS "${_prism_pack_work}/pack.stamp")
endif()
