# --version prints the version and how the build was made, on stdout, and
# exits 0; a run prints the one-line header and the dependency line on stderr
# (not stdout), and --no-banner leaves them out. Both name the MDL SDK library
# the materials compile with, and a PRISM_MDL_SDK_ROOT naming another SDK than
# the build's is a warning on stderr. CITATION.cff names the same version.
# -DPRISMRT=<exe> -DVERSION=<x.y.zsuffix> -DCITATION=<CITATION.cff> -DOUTPUT=<dir>
# [-DMDL_SDK_DIR=<the build's MDL SDK>]
file(STRINGS "${CITATION}" citation REGEX "^version: ")
if(NOT citation STREQUAL "version: ${VERSION}")
    message(FATAL_ERROR "CITATION.cff has \"${citation}\", not \"version: ${VERSION}\"")
endif()
file(MAKE_DIRECTORY "${OUTPUT}")
# The configured SDK unless a case below sets another.
unset(ENV{PRISM_MDL_SDK_ROOT})
execute_process(COMMAND "${PRISMRT}" --version
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "--version exited ${result}:\n${out}\n${err}")
endif()
string(FIND "${out}" "PrismRT ${VERSION}" found)
if(found LESS 0)
    message(FATAL_ERROR "--version does not name PrismRT ${VERSION}:\n${out}")
endif()
if(NOT out MATCHES "commit: ([0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f]+|unknown)")
    message(FATAL_ERROR "--version has no commit hash (or \"unknown\"):\n${out}")
endif()
foreach(field "built: " "compiler: " "devices: " "dependencies:" "OpenUSD " "MaterialX " "Embree " "mdl sdk: "
        "  version: " "  fixes: ")
    string(FIND "${out}" "${field}" found)
    if(found LESS 0)
        message(FATAL_ERROR "--version lacks \"${field}\":\n${out}")
    endif()
endforeach()

if(NOT out MATCHES "mdl sdk: [^\n]*mdl_sdk")
    message(FATAL_ERROR "--version does not name the MDL SDK library:\n${out}")
endif()
if(err MATCHES "overrides the MDL SDK")
    message(FATAL_ERROR "a warning about an override without one:\n${err}")
endif()

# The header on stderr of a run that stops at an argument error (nothing renders).
execute_process(COMMAND "${PRISMRT}" --scene does_not_exist.usda --camera /C --output "${OUTPUT}/never.png"
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
string(FIND "${err}" "PrismRT ${VERSION}" found)
if(found LESS 0)
    message(FATAL_ERROR "no version header on stderr:\n${err}")
endif()
string(FIND "${out}" "PrismRT ${VERSION}" found)
if(NOT found LESS 0)
    message(FATAL_ERROR "the version header is on stdout:\n${out}")
endif()
if(NOT err MATCHES "\n  Libraries  [^\n]*MDL SDK [0-9][^\n]*\\(")
    message(FATAL_ERROR "the banner does not name the MDL SDK in the Libraries row:\n${err}")
endif()
foreach(row "Devices" "Libraries" "3D inputs" "Image inputs" "Image outputs")
    if(NOT err MATCHES "\n  ${row} ")
        message(FATAL_ERROR "the banner has no ${row} row:\n${err}")
    endif()
endforeach()
execute_process(COMMAND "${PRISMRT}" --no-banner --scene does_not_exist.usda --camera /C --output "${OUTPUT}/never.png"
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
string(FIND "${err}" "PrismRT ${VERSION}" found)
if(NOT found LESS 0)
    message(FATAL_ERROR "--no-banner still printed the header:\n${err}")
endif()

# PRISM_MDL_SDK_ROOT naming another directory than the build's SDK: a warning on
# stderr, with or without the banner (only where the build's SDK exists here).
if(MDL_SDK_DIR AND IS_DIRECTORY "${MDL_SDK_DIR}")
    set(ENV{PRISM_MDL_SDK_ROOT} "${OUTPUT}")
    foreach(args "--version" "--no-banner;--scene;does_not_exist.usda;--camera;/C;--output;${OUTPUT}/never.png")
        execute_process(COMMAND "${PRISMRT}" ${args} RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
        if(NOT err MATCHES "Warning: PRISM_MDL_SDK_ROOT \\([^\n]*\\) overrides the MDL SDK this build was configured with")
            message(FATAL_ERROR "no warning about PRISM_MDL_SDK_ROOT (${args}):\n${err}")
        endif()
    endforeach()
    set(ENV{PRISM_MDL_SDK_ROOT} "${MDL_SDK_DIR}")
    execute_process(COMMAND "${PRISMRT}" --version RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(err MATCHES "overrides the MDL SDK")
        message(FATAL_ERROR "a warning although PRISM_MDL_SDK_ROOT names the build's SDK:\n${err}")
    endif()
    unset(ENV{PRISM_MDL_SDK_ROOT})
endif()
