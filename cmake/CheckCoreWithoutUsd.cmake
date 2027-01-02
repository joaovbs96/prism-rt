# prism_core_without_usd_test (PrismCoreWithoutUsd.cmake): the generated build
# settings of the core library hold no pxr target and no include directory
# that only USD provides (CoreUsdOffenders.cmake). Run with
# cmake -DSETTINGS=<settings.cmake> -P.
cmake_minimum_required(VERSION 3.20)
if(NOT SETTINGS OR NOT EXISTS "${SETTINGS}")
    message(FATAL_ERROR "core build settings not found: ${SETTINGS}")
endif()
include("${SETTINGS}")
include("${CMAKE_CURRENT_LIST_DIR}/CoreUsdOffenders.cmake")
if(NOT CORE_INCLUDES)
    message(FATAL_ERROR "the core library has no include directories recorded")
endif()
prism_core_usd_offenders(_failures LINKS ${CORE_LINKS} PXR_TARGETS ${PXR_TARGETS}
    INCLUDES ${CORE_INCLUDES} PXR_INCLUDES ${PXR_INCLUDES} SHARED_INCLUDES ${SHARED_INCLUDES})
if(_failures)
    message(FATAL_ERROR "The core library depends on USD: ${_failures}")
endif()
list(LENGTH CORE_INCLUDES _includes)
list(LENGTH CORE_LINKS _links)
message(STATUS "core without USD: ${_includes} include directories, ${_links} linked targets, none from pxr")
