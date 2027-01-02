# prism_core_usd_offenders(<out> LINKS ... PXR_TARGETS ... INCLUDES ...
#     PXR_INCLUDES ... SHARED_INCLUDES ...): the USD dependencies of the core
# library, for PrismCoreWithoutUsd.cmake (at configure time) and
# CheckCoreWithoutUsd.cmake (on the generated build settings).
#
# LINKS is the core's link closure, PXR_TARGETS the pxr targets, INCLUDES its
# include directories, PXR_INCLUDES the pxr include directories and
# SHARED_INCLUDES the include directories of the imported non-pxr targets in
# its link closure. Every pxr target in the closure is a USD dependency. A pxr
# include directory on the include path is one only when it is USD's alone:
# in one merged prefix (a distribution's /usr, conda, Homebrew, a dependency
# bundle) USD's headers sit in the include directory of the other libraries,
# where the core reaches them whatever it links, and the target check is what
# catches a real dependency.
function(prism_core_usd_offenders out)
    cmake_parse_arguments(P "" "" "LINKS;PXR_TARGETS;INCLUDES;PXR_INCLUDES;SHARED_INCLUDES" ${ARGN})
    set(_offenders "")
    foreach(_link IN LISTS P_LINKS)
        if(_link IN_LIST P_PXR_TARGETS)
            list(APPEND _offenders "target ${_link}")
        endif()
    endforeach()
    set(_shared "")
    foreach(_dir IN LISTS P_SHARED_INCLUDES)
        file(TO_CMAKE_PATH "${_dir}" _dir)
        list(APPEND _shared "${_dir}")
    endforeach()
    foreach(_pxr IN LISTS P_PXR_INCLUDES)
        file(TO_CMAKE_PATH "${_pxr}" _pxr)
        if(_pxr IN_LIST _shared)
            continue()
        endif()
        foreach(_include IN LISTS P_INCLUDES)
            file(TO_CMAKE_PATH "${_include}" _include)
            if(_include STREQUAL _pxr)
                list(APPEND _offenders "include directory ${_pxr}")
            endif()
        endforeach()
    endforeach()
    list(REMOVE_DUPLICATES _offenders)
    set(${out} "${_offenders}" PARENT_SCOPE)
endfunction()
