# The core library has no USD: no pxr target is in its link closure, and no
# include directory that only USD provides is on its include path, so a core
# source that includes a pxr header does not compile unless USD shares its
# include directory with the core's other dependencies (one merged prefix;
# CoreUsdOffenders.cmake).
#
# prism_check_core_without_usd(<target>) fails the configure when that does
# not hold; prism_core_without_usd_test (prism_add_core_without_usd_test)
# checks the generated build settings again (include directories as the generator
# evaluates them, transitive usage requirements included).

include("${CMAKE_CURRENT_LIST_DIR}/CoreUsdOffenders.cmake")

# Targets <target> links, directly or through the link interfaces of the
# targets it links (generator expressions unwrapped).
function(_prism_link_closure target out)
    set(seen "")
    set(queue "${target}")
    while(queue)
        list(POP_FRONT queue item)
        if(item IN_LIST seen OR NOT TARGET "${item}")
            continue()
        endif()
        list(APPEND seen "${item}")
        get_target_property(_aliased "${item}" ALIASED_TARGET)
        if(_aliased)
            list(APPEND queue "${_aliased}")
            continue()
        endif()
        get_target_property(_imported "${item}" IMPORTED)
        get_target_property(_type "${item}" TYPE)
        set(_links "")
        if(NOT _imported AND NOT _type STREQUAL "INTERFACE_LIBRARY")
            get_target_property(_direct "${item}" LINK_LIBRARIES)
            if(_direct)
                list(APPEND _links ${_direct})
            endif()
        endif()
        get_target_property(_interface "${item}" INTERFACE_LINK_LIBRARIES)
        if(_interface)
            list(APPEND _links ${_interface})
        endif()
        foreach(_link IN LISTS _links)
            # $<LINK_ONLY:x>, $<$<CONFIG:..>:x>, ...: keep the names inside.
            string(REGEX REPLACE "\\$<[^:>]*:" "" _link "${_link}")
            string(REPLACE ">" "" _link "${_link}")
            string(REPLACE "," ";" _parts "${_link}")
            list(APPEND queue ${_parts})
        endforeach()
    endwhile()
    set(${out} "${seen}" PARENT_SCOPE)
endfunction()

function(prism_check_core_without_usd target)
    _prism_link_closure(${target} _closure)
    set(_pxr_targets "")
    foreach(_lib IN LISTS PXR_LIBRARIES)
        if(TARGET "${_lib}")
            list(APPEND _pxr_targets "${_lib}")
        endif()
    endforeach()
    set(_includes "")
    set(_shared "")
    set(_shared_genex "")
    foreach(_item IN LISTS _closure)
        get_target_property(_dirs "${_item}" INTERFACE_INCLUDE_DIRECTORIES)
        if(_dirs)
            list(APPEND _includes ${_dirs})
        endif()
        # Only imported targets share: a target of this project that exports
        # USD's include directory is a USD dependency of its own.
        get_target_property(_imported "${_item}" IMPORTED)
        if(_imported AND NOT _item IN_LIST _pxr_targets)
            if(_dirs)
                list(APPEND _shared ${_dirs})
            endif()
            list(APPEND _shared_genex "$<TARGET_PROPERTY:${_item},INTERFACE_INCLUDE_DIRECTORIES>")
        endif()
    endforeach()
    get_target_property(_own "${target}" INCLUDE_DIRECTORIES)
    if(_own)
        list(APPEND _includes ${_own})
    endif()
    prism_core_usd_offenders(_offenders LINKS ${_closure} PXR_TARGETS ${_pxr_targets}
        INCLUDES ${_includes} PXR_INCLUDES ${PXR_INCLUDE_DIRS} SHARED_INCLUDES ${_shared})
    if(_offenders)
        message(FATAL_ERROR "The core library '${target}' must not depend on USD, but it reaches: ${_offenders}")
    endif()
    list(LENGTH _closure _count)
    message(STATUS "PrismRT: the core library '${target}' links no USD (${_count} targets in its link closure)")

    # The generator's view: include directories with transitive usage
    # requirements, checked by a test (catches pxr include paths that reach
    # the core through generator expressions).
    set(_settings "${CMAKE_BINARY_DIR}/core_without_usd/$<CONFIG>/settings.cmake")
    file(GENERATE OUTPUT "${_settings}" CONTENT
"set(CORE_INCLUDES [==[$<TARGET_PROPERTY:${target},INCLUDE_DIRECTORIES>]==])
set(CORE_LINKS [==[${_closure}]==])
set(PXR_TARGETS [==[${_pxr_targets}]==])
set(PXR_INCLUDES [==[${PXR_INCLUDE_DIRS}]==])
set(SHARED_INCLUDES [==[${_shared_genex}]==])
")
endfunction()

# The test of those settings (call where testing is enabled), and the tests
# of the check itself on made-up settings: it fails on a linked pxr target
# (also when USD shares the include directory) and on an include directory
# only USD provides, and passes when USD shares the include directory of an
# imported dependency.
function(prism_add_core_without_usd_test)
    set(_check "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/CheckCoreWithoutUsd.cmake")
    add_test(NAME prism_core_without_usd_test
        COMMAND ${CMAKE_COMMAND} -DSETTINGS=${CMAKE_BINARY_DIR}/core_without_usd/$<CONFIG>/settings.cmake
                -P "${_check}")
    # name|links|include directories|shared include directories|expected
    # output; lists separated by commas.
    set(_cases
        "links_usd|prism,usd|/prefix/include|/prefix/include|The core library depends on USD: target usd"
        "usd_only_include|prism|/usd/include||The core library depends on USD: include directory /usd/include"
        "shared_prefix|prism,tbb|/prefix/include|/prefix/include|none from pxr")
    foreach(_case IN LISTS _cases)
        string(REPLACE "|" ";" _fields "${_case}")
        list(GET _fields 0 _name)
        list(GET _fields 1 _links)
        list(GET _fields 2 _includes)
        list(GET _fields 3 _shared)
        list(GET _fields 4 _expected)
        foreach(_list _links _includes _shared)
            string(REPLACE "," ";" ${_list} "${${_list}}")
        endforeach()
        set(_settings "${CMAKE_BINARY_DIR}/core_without_usd/check_${_name}.cmake")
        file(WRITE "${_settings}" "set(CORE_INCLUDES [==[${_includes}]==])
set(CORE_LINKS [==[${_links}]==])
set(PXR_TARGETS [==[usd]==])
set(PXR_INCLUDES [==[/prefix/include;/usd/include]==])
set(SHARED_INCLUDES [==[${_shared}]==])
")
        add_test(NAME prism_core_without_usd_check_${_name}
            COMMAND ${CMAKE_COMMAND} -DSETTINGS=${_settings} -P "${_check}")
        set_tests_properties(prism_core_without_usd_check_${_name} PROPERTIES
            PASS_REGULAR_EXPRESSION "${_expected}")
    endforeach()
endfunction()
