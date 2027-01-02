# prism_relocatable_install: a Linux install names no directory of the build machine absolutely
# (cmake/PrismRelocatableInstall.cmake, cmake/PrismRelocateRuntime.cmake). Installs the build into
# OUTPUT, a prefix other than the configured one, and checks that every root of bin/prism-runtime.json
# is relative to bin and resolves there, and that every RUNPATH entry of the installed binaries starts
# with $ORIGIN and resolves from OUTPUT (the entries are computed at install time for the prefix
# installed to, cmake/PrismInstallRpath.cmake).
# -DBUILD_DIR=<build tree> -DOUTPUT=<scratch prefix> -DCONFIGURED_PREFIX=<CMAKE_INSTALL_PREFIX>
# -DBINDIR=<bin> -DLIBDIR=<lib> -DREADELF=<readelf>
file(REMOVE_RECURSE "${OUTPUT}")
execute_process(COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --prefix "${OUTPUT}"
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "cmake --install failed (${result}):\n${out}\n${err}")
endif()
set(failures "")

# The runtime roots: relative, and resolving from the installed bin.
set(json_file "${OUTPUT}/${BINDIR}/prism-runtime.json")
file(READ "${json_file}" json)
string(JSON count LENGTH "${json}")
math(EXPR last "${count} - 1")
foreach(index RANGE ${last})
    string(JSON key MEMBER "${json}" ${index})
    string(JSON value GET "${json}" "${key}")
    if(value STREQUAL "")
        continue()
    endif()
    # libraryDirs: a ':'-separated list, each entry checked.
    set(entries "${value}")
    if(key STREQUAL "libraryDirs")
        string(REPLACE ":" ";" entries "${value}")
    endif()
    foreach(entry IN LISTS entries)
        if(IS_ABSOLUTE "${entry}")
            list(APPEND failures "prism-runtime.json ${key} is absolute: ${entry}")
            continue()
        endif()
        get_filename_component(resolved "${entry}" ABSOLUTE BASE_DIR "${OUTPUT}/${BINDIR}")
        if(NOT EXISTS "${resolved}" AND NOT key MATCHES "^(pluginPath|usdviewPluginPath)$")
            list(APPEND failures "prism-runtime.json ${key} = ${entry} does not resolve (${resolved})")
        endif()
    endforeach()
endforeach()

# The binaries' RUNPATH: $ORIGIN entries only, resolving from the prefix installed to.
get_filename_component(output_prefix "${OUTPUT}" ABSOLUTE)
get_filename_component(configured_prefix "${CONFIGURED_PREFIX}" ABSOLUTE)
if(output_prefix STREQUAL configured_prefix)
    message(FATAL_ERROR "OUTPUT must differ from the configured prefix: ${OUTPUT}")
endif()
foreach(binary "${BINDIR}/PrismRT" "${LIBDIR}/libprism.so" "${LIBDIR}/libprism_usd.so"
               "${LIBDIR}/usd/plugins/prism/plugin/hdPrism.so"
               "${LIBDIR}/usd/plugins/prism/plugin/hdPrismImaging.so")
    if(NOT EXISTS "${OUTPUT}/${binary}")
        continue()
    endif()
    execute_process(COMMAND "${READELF}" -d "${OUTPUT}/${binary}" OUTPUT_VARIABLE dynamic RESULT_VARIABLE result)
    if(NOT result EQUAL 0 OR NOT dynamic MATCHES "Library r(un)?path: \\[([^\n]*)\\]" OR CMAKE_MATCH_2 STREQUAL "")
        list(APPEND failures "${binary}: no RUNPATH")
        continue()
    endif()
    set(runpath "${CMAKE_MATCH_2}")
    string(REPLACE ":" ";" entries "${runpath}")
    get_filename_component(origin "${output_prefix}/${binary}" DIRECTORY)
    foreach(entry IN LISTS entries)
        if(NOT entry MATCHES "^\\$ORIGIN(/|$)")
            list(APPEND failures "${binary}: RUNPATH entry not relative to $ORIGIN: ${entry}")
            continue()
        endif()
        string(REGEX REPLACE "^\\$ORIGIN" "${origin}" resolved "${entry}")
        get_filename_component(resolved "${resolved}" ABSOLUTE)
        if(NOT IS_DIRECTORY "${resolved}")
            list(APPEND failures "${binary}: RUNPATH entry ${entry} does not resolve (${resolved})")
        endif()
    endforeach()
    message(STATUS "${binary}: ${runpath}")
endforeach()

# Houdini's dialogs are installed with the delegate.
if(EXISTS "${OUTPUT}/${LIBDIR}/usd/plugins/prism/plugin/hdPrism.so" AND NOT EXISTS
        "${OUTPUT}/${LIBDIR}/usd/plugins/prism/houdini_plugins/soho/parameters/HdPrismRendererPlugin_Global.ds")
    list(APPEND failures "the Houdini dialogs are not installed")
endif()

if(failures)
    list(JOIN failures "\n" text)
    message(FATAL_ERROR "${text}")
endif()
message(STATUS "relocatable install: ok")
