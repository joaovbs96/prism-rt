# A Linux install that names no directory of the build machine absolutely:
# - the installed binaries' RUNPATH: the prism libraries and the dependencies' library directories
#   relative to each binary ($ORIGIN), computed at install time for the prefix the install writes to
#   (cmake --install --prefix; cmake/PrismInstallRpath.cmake), so any prefix finds both
#   (CMAKE_INSTALL_RPATH_USE_LINK_PATH would name the dependencies absolutely).
# - bin/prism-runtime.json: its roots relative to bin, written at install time
#   (cmake/PrismRelocateRuntime.cmake), so they follow the actual prefix.

# The directories of the shared libraries the targets link, through imported targets' locations and
# link interfaces; system directories and the build tree left out. Also prism-runtime.json's
# libraryDirs (CMakeLists.txt).
function(prism_dependency_library_dirs out_var)
    set(stack ${ARGN})
    set(seen "")
    set(dirs "")
    while(stack)
        list(POP_FRONT stack item)
        if(item IN_LIST seen)
            continue()
        endif()
        list(APPEND seen "${item}")
        if(NOT TARGET "${item}")
            if(IS_ABSOLUTE "${item}" AND item MATCHES "\\.(so(\\.[0-9]+)*|dylib)$")
                get_filename_component(dir "${item}" DIRECTORY)
                list(APPEND dirs "${dir}")
            endif()
            continue()
        endif()
        get_target_property(aliased "${item}" ALIASED_TARGET)
        if(aliased)
            list(APPEND stack "${aliased}")
            continue()
        endif()
        get_target_property(imported "${item}" IMPORTED)
        get_target_property(type "${item}" TYPE)
        if(imported AND type MATCHES "SHARED_LIBRARY|UNKNOWN_LIBRARY")
            foreach(property IMPORTED_LOCATION_RELWITHDEBINFO IMPORTED_LOCATION_RELEASE
                             IMPORTED_LOCATION_NOCONFIG IMPORTED_LOCATION)
                get_target_property(location "${item}" ${property})
                if(location)
                    get_filename_component(dir "${location}" DIRECTORY)
                    list(APPEND dirs "${dir}")
                    break()
                endif()
            endforeach()
        endif()
        set(properties INTERFACE_LINK_LIBRARIES)
        if(NOT imported AND NOT type STREQUAL "INTERFACE_LIBRARY")
            list(APPEND properties LINK_LIBRARIES)
        endif()
        foreach(property IN LISTS properties)
            get_target_property(libraries "${item}" ${property})
            if(NOT libraries)
                continue()
            endif()
            foreach(library IN LISTS libraries)
                # $<LINK_ONLY:...> and $<BUILD_INTERFACE:...> (cmake/PrismPackage.cmake), in either order.
                foreach(pass 1 2)
                    string(REGEX REPLACE "^\\$<LINK_ONLY:(.*)>$" "\\1" library "${library}")
                    string(REGEX REPLACE "^\\$<BUILD_INTERFACE:(.*)>$" "\\1" library "${library}")
                endforeach()
                # A weakly linked library (OIDN on macOS): $<LINK_LIBRARY:WEAK_LIBRARY,target>.
                string(REGEX REPLACE "^\\$<LINK_LIBRARY:[A-Z_]+,([^>$]*)>$" "\\1" library "${library}")
                if(NOT library MATCHES "\\$<")
                    list(APPEND stack "${library}")
                endif()
            endforeach()
        endforeach()
    endwhile()
    set(kept "")
    foreach(dir IN LISTS dirs)
        get_filename_component(dir "${dir}" ABSOLUTE)
        if(dir MATCHES "^(/usr)?/lib(64|32|/x86_64-linux-gnu)?$" OR dir MATCHES "^/System/"
           OR dir MATCHES "\\.sdk/System/" OR dir MATCHES "^${CMAKE_BINARY_DIR}(/|$)")
            continue()
        endif()
        list(APPEND kept "${dir}")
    endforeach()
    list(REMOVE_DUPLICATES kept)
    set(${out_var} "${kept}" PARENT_SCOPE)
endfunction()

# RUNPATH of `target`, installed to `destination` (relative to the prefix): $ORIGIN-relative entries
# for the prism libraries' directory, the dependencies' library directories and the extra $ORIGIN
# entries other modules added (the Hydra plug-in's). INSTALL_RPATH holds them for CMAKE_INSTALL_PREFIX,
# with room to spare: install(TARGETS) writes it, and cmake/PrismInstallRpath.cmake then replaces it in
# the installed file with the entries for the prefix actually installed to (a RUNPATH is rewritten in
# place, so the space must be reserved in the build tree's binary, which CMake pads to INSTALL_RPATH).
# Call after the target's install(TARGETS).
function(prism_relative_install_rpath target destination)
    if(NOT TARGET "${target}")
        return()
    endif()
    prism_dependency_library_dirs(dirs "${target}")
    # Extra entries other modules added (the Hydra plug-in's OpenUSD root, as $ORIGIN paths). The
    # default CMAKE_INSTALL_RPATH every target starts with ($ORIGIN/../lib) is left out: the prism
    # libraries' directory is computed above for the target's own destination, and the default does
    # not resolve from a binary installed elsewhere than bin or lib (the Hydra plug-in).
    get_target_property(extra "${target}" INSTALL_RPATH)
    set(extra_origin "")
    foreach(entry IN LISTS extra)
        if(entry MATCHES "^\\$ORIGIN" AND NOT entry IN_LIST CMAKE_INSTALL_RPATH)
            list(APPEND extra_origin "${entry}")
        endif()
    endforeach()
    set(PRISM_RPATH_DESTINATION "${destination}")
    set(PRISM_RPATH_LIBDIR "${CMAKE_INSTALL_LIBDIR}")
    set(PRISM_RPATH_DEPENDENCY_DIRS "${dirs}")
    set(PRISM_RPATH_EXTRA "${extra_origin}")
    set(PRISM_RPATH_PREFIX "${CMAKE_INSTALL_PREFIX}")
    include("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/PrismInstallRpath.cmake")
    # 1024 bytes more than the configured prefix needs: a deeper prefix's longer relative paths fit.
    string(REPEAT "_" 1024 padding)
    list(APPEND PRISM_RUNPATH "$ORIGIN/${padding}")
    set_target_properties("${target}" PROPERTIES INSTALL_RPATH "${PRISM_RUNPATH}" INSTALL_RPATH_USE_LINK_PATH OFF)
    install(CODE "set(PRISM_RPATH_FILE [==[$<TARGET_FILE_NAME:${target}>]==])
set(PRISM_RPATH_DESTINATION [==[${destination}]==])
set(PRISM_RPATH_LIBDIR [==[${CMAKE_INSTALL_LIBDIR}]==])
set(PRISM_RPATH_DEPENDENCY_DIRS [==[${dirs}]==])
set(PRISM_RPATH_EXTRA [==[${extra_origin}]==])
unset(PRISM_RPATH_PREFIX)
include([==[${CMAKE_CURRENT_FUNCTION_LIST_DIR}/PrismInstallRpath.cmake]==])")
endfunction()

if(UNIX AND NOT APPLE)
    prism_relative_install_rpath(PrismRT "${CMAKE_INSTALL_BINDIR}")
    prism_relative_install_rpath(prism "${CMAKE_INSTALL_LIBDIR}")
    prism_relative_install_rpath(prism_usd "${CMAKE_INSTALL_LIBDIR}")
    prism_relative_install_rpath(hdPrism "${CMAKE_INSTALL_LIBDIR}/usd/plugins/prism/plugin")
    prism_relative_install_rpath(hdPrismImaging "${CMAKE_INSTALL_LIBDIR}/usd/plugins/prism/plugin")
endif()
