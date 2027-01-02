# The dependency stack pinned by the external/prism-rt-deps submodule.
#
# The submodule must be present (it holds the pins the version checks need even when a developer uses
# their own stack). When PRISM_DEPS_PREFIX names an extracted prefix (tools/fetch_deps.py writes
# <prefix>/prism-deps.cmake, which sets it with CMAKE_PREFIX_PATH and the other roots; the bundle-*
# presets read it from the environment), its manifest must be the pinned stack's.
# Configure never downloads anything.

set(PRISM_DEPS_PINS "${CMAKE_CURRENT_LIST_DIR}/../external/prism-rt-deps/pins.json")
get_filename_component(PRISM_DEPS_PINS "${PRISM_DEPS_PINS}" ABSOLUTE)
if(NOT EXISTS "${PRISM_DEPS_PINS}")
    message(FATAL_ERROR "external/prism-rt-deps/pins.json is missing: run `git submodule update --init --recursive`")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PRISM_DEPS_PINS}")
file(READ "${PRISM_DEPS_PINS}" _prism_deps_pins)
string(JSON PRISM_DEPS_PINNED_STACK GET "${_prism_deps_pins}" stack)
set(PRISM_DEPS_PINNED_STACK "stack-${PRISM_DEPS_PINNED_STACK}")

set(PRISM_DEPS_PREFIX "$ENV{PRISM_DEPS_PREFIX}" CACHE PATH "Extracted dependency prefix (tools/fetch_deps.py)")
set(PRISM_DEPS_BUNDLE_ID "")
if(PRISM_DEPS_PREFIX)
    set(_prism_deps_manifest "${PRISM_DEPS_PREFIX}/share/prism-rt-deps/manifest.json")
    if(NOT EXISTS "${PRISM_DEPS_PREFIX}/.complete" OR NOT EXISTS "${_prism_deps_manifest}")
        message(FATAL_ERROR "${PRISM_DEPS_PREFIX} is not a complete dependency prefix: run python tools/fetch_deps.py --profile full")
    endif()
    file(READ "${_prism_deps_manifest}" _prism_deps_manifest_text)
    string(JSON _prism_deps_prefix_stack GET "${_prism_deps_manifest_text}" stack)
    if(NOT _prism_deps_prefix_stack STREQUAL PRISM_DEPS_PINNED_STACK)
        message(FATAL_ERROR "${PRISM_DEPS_PREFIX} holds ${_prism_deps_prefix_stack}, the submodule pins ${PRISM_DEPS_PINNED_STACK}")
    endif()
    set(PRISM_DEPS_BUNDLE_ID "${PRISM_DEPS_PINNED_STACK}")
    message(STATUS "Dependencies: ${PRISM_DEPS_BUNDLE_ID} in ${PRISM_DEPS_PREFIX}")
endif()
