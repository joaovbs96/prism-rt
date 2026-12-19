# Builds ShadingLanguageX's compiler library (mxslc++, stock sources, unmodified)
# against an installed MaterialX and installs it as a static library with its
# headers, its SLX standard library and a CMake package (mxslcConfig.cmake).
# Upstream has no install rules and needs a newer CMake than PrismRT does, so
# this project lists the library's sources itself (source/**.cpp; the
# executable, the tests and the language bindings are not built).
#
#   cmake -S tools/mxslc -B <build> -DMXSLC_SOURCE_DIR=<checkout>/mxslc++ \
#         -DMaterialX_DIR=<MaterialX>/lib/cmake/MaterialX -DCMAKE_INSTALL_PREFIX=<prefix>
#   cmake --build <build> --config RelWithDebInfo
#   cmake --install <build> --config RelWithDebInfo
cmake_minimum_required(VERSION 3.24)
project(mxslc_build CXX)

set(MXSLC_SOURCE_DIR "" CACHE PATH "The mxslc++ folder of a ShadingLanguageX checkout")
set(MXSLC_VERSION "" CACHE STRING "The release the checkout is at (recorded in the package)")
if(NOT EXISTS "${MXSLC_SOURCE_DIR}/source/compile.cpp")
    message(FATAL_ERROR "MXSLC_SOURCE_DIR must name the mxslc++ folder of a ShadingLanguageX checkout")
endif()
find_package(MaterialX CONFIG REQUIRED)

file(GLOB_RECURSE _mxslc_sources CONFIGURE_DEPENDS "${MXSLC_SOURCE_DIR}/source/*.cpp")
add_library(mxslc_lib STATIC ${_mxslc_sources})
set_target_properties(mxslc_lib PROPERTIES
    OUTPUT_NAME mxslc
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
target_include_directories(mxslc_lib
    PUBLIC "$<BUILD_INTERFACE:${MXSLC_SOURCE_DIR}/include>" "$<INSTALL_INTERFACE:include/mxslc>"
    PRIVATE "${MXSLC_SOURCE_DIR}/source")
# Core and Format only, as upstream; the MaterialX of the consumer.
target_link_libraries(mxslc_lib PUBLIC MaterialXCore MaterialXFormat)
if(UNIX AND NOT APPLE)
    target_link_libraries(mxslc_lib PUBLIC dl)
endif()
if(MSVC)
    target_compile_options(mxslc_lib PRIVATE /bigobj /permissive- /Zc:__cplusplus)
endif()

install(TARGETS mxslc_lib EXPORT mxslcTargets ARCHIVE DESTINATION lib)
install(DIRECTORY "${MXSLC_SOURCE_DIR}/include/" DESTINATION include/mxslc FILES_MATCHING PATTERN "*.h")
install(FILES "${MXSLC_SOURCE_DIR}/libraries/stdlib.mxsl" DESTINATION share/mxslc/libraries)
install(FILES "${MXSLC_SOURCE_DIR}/../LICENSE" DESTINATION share/mxslc RENAME LICENSE)
install(EXPORT mxslcTargets FILE mxslcTargets.cmake NAMESPACE mxslc:: DESTINATION lib/cmake/mxslc)

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/mxslcConfig.cmake" [=[
include(CMakeFindDependencyMacro)
find_dependency(MaterialX CONFIG)
get_filename_component(_mxslc_prefix "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include("${CMAKE_CURRENT_LIST_DIR}/mxslcTargets.cmake")
# The SLX standard library mxslc reads from <root>/libraries/stdlib.mxsl.
set(mxslc_STDLIB "${_mxslc_prefix}/share/mxslc/libraries/stdlib.mxsl")
]=])
file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/mxslcConfig.cmake" "set(mxslc_VERSION \"${MXSLC_VERSION}\")\n")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/mxslcConfig.cmake" DESTINATION lib/cmake/mxslc)
