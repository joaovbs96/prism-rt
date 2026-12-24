# The 1.x compatibility contract (docs/site/versioning.md): the command line's
# flags and exit status, the prism:* render settings with their defaults, the
# prismrt Python API and the C++ API stay compatible. tools/contract/ compares
# the build with the baselines in tests/contract/ (label contract, no GPU);
# tools/contract/update_baseline.py records additions and refuses breaks.

# Every declaration of the C++ API baseline used as client code uses it
# (generated from tests/contract/cpp_api.json): a header change that breaks
# source compatibility fails the build. The templates are used by hand in
# api_usage_templates.cpp.
add_library(prism_contract_api_usage OBJECT
    tests/contract/api_usage.cpp tests/contract/api_usage_templates.cpp)
target_link_libraries(prism_contract_api_usage PRIVATE prism_usd)
set_target_properties(prism_contract_api_usage PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

if(NOT Python3_EXECUTABLE)
    return()
endif()

set(_prism_contract_check "${CMAKE_CURRENT_SOURCE_DIR}/tools/contract/check.py")
set(_prism_contract_kinds cpp usage)
if(PRISM_BUILD_HYDRA)
    list(APPEND _prism_contract_kinds cli settings)
endif()
if(PRISM_BUILD_HYDRA AND PRISM_BUILD_PYTHON)
    list(APPEND _prism_contract_kinds python)
endif()
foreach(_kind IN LISTS _prism_contract_kinds)
    set(_args --kind ${_kind})
    if(_kind STREQUAL "cli" OR _kind STREQUAL "settings")
        list(APPEND _args --dump $<TARGET_FILE:prism_hydra_scene_bridge_test> --cli $<TARGET_FILE:PrismRT>)
    elseif(_kind STREQUAL "python")
        list(APPEND _args --package "${CMAKE_BINARY_DIR}/python" --pxr "${PRISM_USD_ROOT}/lib/python")
    endif()
    add_test(NAME prism_contract_${_kind} COMMAND "${Python3_EXECUTABLE}" "${_prism_contract_check}" ${_args})
    set_tests_properties(prism_contract_${_kind} PROPERTIES LABELS contract TIMEOUT 300
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1;PRISM_PIXEL_FILTER=")
endforeach()

# The settings coverage table (tests/contract/setting_coverage.json): every
# prism: key, field of the settings structures, Python attribute and CLI flag
# is listed with its counterparts in the other front ends or the reason it has
# none (docs/settings_reference.md is generated from it).
if(PRISM_BUILD_HYDRA)
    set(_prism_coverage_args --dump $<TARGET_FILE:prism_hydra_scene_bridge_test> --cli $<TARGET_FILE:PrismRT>)
    if(PRISM_BUILD_PYTHON)
        list(APPEND _prism_coverage_args --package "${CMAKE_BINARY_DIR}/python" --pxr "${PRISM_USD_ROOT}/lib/python")
    endif()
    add_test(NAME prism_contract_coverage
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/contract/check_coverage.py" ${_prism_coverage_args})
    set_tests_properties(prism_contract_coverage PROPERTIES LABELS contract TIMEOUT 300
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1" PASS_REGULAR_EXPRESSION "settings coverage: ok")
endif()

if(PRISM_BUILD_HYDRA)
    add_test(NAME prism_contract_cli_exit
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/contract/cli_exit.py"
            $<TARGET_FILE:PrismRT> "${CMAKE_BINARY_DIR}/contract_cli_exit")
    set_tests_properties(prism_contract_cli_exit PROPERTIES LABELS contract TIMEOUT 300
        ENVIRONMENT "${_prism_test_environment};PRISM_DISABLE_VULKAN=1" PASS_REGULAR_EXPRESSION "cli exit: ok")
endif()
