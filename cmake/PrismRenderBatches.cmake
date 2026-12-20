# Render test cases run several to a process.
#
# Most CPU render tests are one render whose image a separate test checks
# (FIXTURES_SETUP / FIXTURES_REQUIRED). Starting a process per render costs
# more than many of these small renders, so the cases are registered with
# prism_add_render_case and grouped into batch tests: one process of a test
# runner renders up to PRISM_TEST_BATCH_SIZE cases one after the other, each
# through the same function as the tool's single-case main
# (tests/common/render_case_batch.h):
#
# - prism_cli_batch: the CLI's runStandaloneCli, from the same objects as
#   PrismRT (prism_cli_objects); test-only, not installed;
# - prism_hydra_render --batch: the Hydra test tool's renderCase.
#
# prism_add_render_case(NAME <test name> TOOL cli|hydra GROUP <family>
#     ARGS <arguments...> [ENVIRONMENT <NAME=value>...] [FIXTURES_SETUP <fixture>...]
#     [ENVIRONMENT_MODIFICATION <NAME=op:value>...] [FAIL_REGULAR_EXPRESSION <regex>...]
#     [RESOURCE_LOCK <lock>...] [LABELS <label>...]
#     [SEPARATE])
#
# records a case: the test `PrismRT <ARGS>` (cli) or `prism_hydra_render
# <ARGS>` (hydra) with these properties. prism_add_render_batches(), called
# after the last case and before the caches and labels are assigned, registers
# them. A case is batched when it renders on the CPU (`--device cpu` for the
# CLI, PRISM_DEVICE=cpu for Hydra; no GPU name), its environment is the
# standard test environment (PRISM_DISABLE_VULKAN=1 allowed; no
# ENVIRONMENT_MODIFICATION), no GPU test requires its fixtures, and at least
# two other cases share its tool, group, tier and properties (except
# FIXTURES_SETUP); otherwise, with
# SEPARATE, or with PRISM_TEST_BATCH=OFF it is registered as its own test,
# exactly as add_test would. A case whose arguments act on the whole process
# (--threads, --time-limit, cache commands, ...) must say SEPARATE: the
# configuration fails otherwise.
#
# A batch test is prism_batch_<tool>_<group>[_<tier>]_<n>. It sets up the
# fixtures of all its cases, carries their shared properties and the cpu
# label, and runs <build>/render_batches/<config>/<batch>.json. Cases a smoke
# or slow test names or requires go into batches of that tier only, labelled
# with it, so a tier pulls in no other cases. Per-case results go to
# <build>/render_tests/junit/<batch>.xml (read by tools/run_ci_tests.py) and
# each case's output to <build>/render_tests/logs/<case>.log.
#
# Tests registered with add_test(NAME ... COMMAND PrismRT|prism_hydra_render ...)
# are adopted as cases of the group "adopted" (see the add_test override below),
# so a render test needs no change to be batched. set_tests_properties on such
# a test records the properties the case supports (ENVIRONMENT,
# ENVIRONMENT_MODIFICATION, FIXTURES_SETUP, FAIL_REGULAR_EXPRESSION,
# RESOURCE_LOCK, LABELS; PRISM_CACHE_DIR is dropped from ENVIRONMENT: a batch
# uses the cache folder of its own test); any other property (PASS_REGULAR_EXPRESSION,
# WILL_FAIL, DEPENDS, FIXTURES_REQUIRED, TIMEOUT, WORKING_DIRECTORY, ...)
# turns the test into an ordinary test at that point, as does a command line
# that acts on the whole process. The property PRISM_RENDER_SEPARATE (set with
# set_tests_properties on such a test) keeps a case in a process of its own.
#
# PRISM_TEST_CASES=<regex> in the environment runs only the matching cases of
# every batch (for one case: ctest -R <its check> with PRISM_TEST_CASES=^<case>$).

option(PRISM_TEST_BATCH "Run CPU render test cases several to a process (OFF: one test per case)" ON)
set(PRISM_TEST_BATCH_SIZE 40 CACHE STRING "The most render cases one batch test runs")

# The runner, the CLI's batch tool and the runner's own test.
add_library(prism_render_case_batch STATIC tests/common/render_case_batch.cpp)
target_include_directories(prism_render_case_batch
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/tests/common"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/external/tinygltf")
target_compile_features(prism_render_case_batch PUBLIC cxx_std_20)

add_executable(prism_cli_batch tests/cli/batch.cpp)
target_include_directories(prism_cli_batch PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/cli")
target_link_libraries(prism_cli_batch PRIVATE prism_render_case_batch prism_cli_objects
    prism_gltf prism_obj prism prism_io prism_usd)
prism_enable_long_paths(prism_cli_batch)
# Beside PrismRT: the same runtime files and assets are found.
set_target_properties(prism_cli_batch PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:PrismRT>")

add_executable(prism_render_case_batch_test tests/unit/tools/render_case_batch_test.cpp)
target_link_libraries(prism_render_case_batch_test PRIVATE prism_render_case_batch)

# Arguments that act on the whole process: such a case runs alone.
set(_prism_render_case_process_options
    "^(--threads|--time-limit|--profile|--cache-dir|--no-cache|--clear-cache|--cache-trim|--cache-info|--exercise|--animation-exercise|--check-transparent-alpha|--list-devices|--version|--help|-h|--batch)$")

function(prism_add_render_case)
    cmake_parse_arguments(C "SEPARATE" "NAME;TOOL;GROUP"
        "ARGS;ENVIRONMENT;ENVIRONMENT_MODIFICATION;FIXTURES_SETUP;FAIL_REGULAR_EXPRESSION;RESOURCE_LOCK;LABELS" ${ARGN})
    if(NOT C_NAME OR NOT C_GROUP OR NOT C_TOOL MATCHES "^(cli|hydra)$")
        message(FATAL_ERROR "prism_add_render_case needs NAME, GROUP and TOOL cli or hydra")
    endif()
    if(C_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "prism_add_render_case(${C_NAME}): unknown arguments ${C_UNPARSED_ARGUMENTS}")
    endif()
    get_property(_cases GLOBAL PROPERTY PRISM_RENDER_CASES)
    if(C_NAME IN_LIST _cases)
        message(FATAL_ERROR "prism_add_render_case: ${C_NAME} is already registered")
    endif()
    if(NOT C_SEPARATE)
        foreach(_argument IN LISTS C_ARGS)
            if(_argument MATCHES "${_prism_render_case_process_options}")
                message(FATAL_ERROR "prism_add_render_case(${C_NAME}): ${_argument} acts on the whole process; "
                                    "give the case SEPARATE")
            endif()
        endforeach()
    endif()
    set_property(GLOBAL APPEND PROPERTY PRISM_RENDER_CASES ${C_NAME})
    foreach(_key TOOL GROUP ARGS ENVIRONMENT ENVIRONMENT_MODIFICATION FIXTURES_SETUP FAIL_REGULAR_EXPRESSION RESOURCE_LOCK LABELS SEPARATE)
        set_property(GLOBAL PROPERTY PRISM_RENDER_CASE_${C_NAME}_${_key} "${C_${_key}}")
    endforeach()
endfunction()

# add_test and set_tests_properties for render tests: see the top of this file.
function(add_test)
    if(ARGV0 STREQUAL "NAME" AND PRISM_TEST_BATCH AND ARGC GREATER 3 AND ARGV2 STREQUAL "COMMAND"
       AND (ARGV3 STREQUAL "PrismRT" OR ARGV3 STREQUAL "prism_hydra_render"))
        set(_plain TRUE)
        math(EXPR _last "${ARGC} - 1")
        foreach(_index RANGE 4 ${_last})
            if("${ARGV${_index}}" MATCHES "^(WORKING_DIRECTORY|CONFIGURATIONS|COMMAND_EXPAND_LISTS)$" OR "${ARGV${_index}}" STREQUAL "")
                set(_plain FALSE)
            endif()
        endforeach()
        if(_plain)
            set(_arguments "")
            if(ARGC GREATER 4)
                foreach(_index RANGE 4 ${_last})
                    list(APPEND _arguments "${ARGV${_index}}")
                endforeach()
            endif()
            set(_separate "")
            foreach(_argument IN LISTS _arguments)
                if(_argument MATCHES "${_prism_render_case_process_options}")
                    set(_separate SEPARATE)
                endif()
            endforeach()
            if(ARGV3 STREQUAL "PrismRT")
                set(_tool cli)
            else()
                set(_tool hydra)
            endif()
            prism_add_render_case(NAME ${ARGV1} TOOL ${_tool} GROUP adopted ARGS ${_arguments} ${_separate})
            set_property(GLOBAL PROPERTY PRISM_RENDER_CASE_${ARGV1}_ADOPTED TRUE)
            return()
        endif()
    endif()
    # Forwarded one by one, a semicolon in an argument escaped.
    set(_forwarded "")
    math(EXPR _last "${ARGC} - 1")
    foreach(_index RANGE ${_last})
        string(REPLACE ";" "\\;" _argument "${ARGV${_index}}")
        list(APPEND _forwarded "${_argument}")
    endforeach()
    _add_test(${_forwarded})
endfunction()

function(set_tests_properties)
    set(_names "")
    set(_index 0)
    while(_index LESS ${ARGC} AND NOT "${ARGV${_index}}" STREQUAL "PROPERTIES")
        list(APPEND _names "${ARGV${_index}}")
        math(EXPR _index "${_index} + 1")
    endwhile()
    math(EXPR _first "${_index} + 1")
    foreach(_name IN LISTS _names)
        get_property(_adopted GLOBAL PROPERTY PRISM_RENDER_CASE_${_name}_ADOPTED)
        get_property(_done GLOBAL PROPERTY PRISM_RENDER_CASE_${_name}_MATERIALIZED)
        set(_position ${_first})
        while(_position LESS ${ARGC})
            math(EXPR _next "${_position} + 1")
            set(_key "${ARGV${_position}}")
            set(_value "${ARGV${_next}}")
            if(_adopted AND NOT _done AND _key STREQUAL "PRISM_RENDER_SEPARATE")
                set_property(GLOBAL PROPERTY PRISM_RENDER_CASE_${_name}_SEPARATE "${_value}")
            elseif(_adopted AND NOT _done AND _key MATCHES "^(ENVIRONMENT|ENVIRONMENT_MODIFICATION|FIXTURES_SETUP|FAIL_REGULAR_EXPRESSION|RESOURCE_LOCK|LABELS)$")
                if(_key STREQUAL "ENVIRONMENT")
                    # A batch has one cache folder (the test's own); a case's would not be read
                    # once the first case has opened the process's caches.
                    set(_entries "${_value}")
                    list(FILTER _entries EXCLUDE REGEX "^PRISM_CACHE_DIR=")
                    set(_value "${_entries}")
                endif()
                set_property(GLOBAL PROPERTY PRISM_RENDER_CASE_${_name}_${_key} "${_value}")
            else()
                if(_adopted AND NOT _done)
                    # A property a case cannot carry: the test becomes an ordinary test.
                    _prism_add_render_case_test(${_name})
                    set(_done TRUE)
                endif()
                _set_tests_properties(${_name} PROPERTIES "${_key}" "${_value}")
            endif()
            math(EXPR _position "${_position} + 2")
        endwhile()
    endforeach()
endfunction()

# The JSON text of a string.
function(_prism_json_string value result)
    string(REPLACE "\\" "\\\\" value "${value}")
    string(REPLACE "\"" "\\\"" value "${value}")
    string(REPLACE "\t" "\\t" value "${value}")
    string(REPLACE "\n" "\\n" value "${value}")
    set(${result} "\"${value}\"" PARENT_SCOPE)
endfunction()

# The JSON array of a list's strings.
function(_prism_json_strings result)
    set(_items "")
    foreach(_value IN LISTS ARGN)
        _prism_json_string("${_value}" _text)
        list(APPEND _items "${_text}")
    endforeach()
    list(JOIN _items ", " _joined)
    set(${result} "[${_joined}]" PARENT_SCOPE)
endfunction()

function(_prism_render_case_tool tool result)
    if(tool STREQUAL "cli")
        set(${result} PrismRT PARENT_SCOPE)
    else()
        set(${result} prism_hydra_render PARENT_SCOPE)
    endif()
endfunction()

# Registers a case as its own test, as add_test would have.
function(_prism_add_render_case_test name)
    get_property(_materialized GLOBAL PROPERTY PRISM_RENDER_CASE_${name}_MATERIALIZED)
    if(_materialized)
        return()
    endif()
    foreach(_key TOOL ARGS ENVIRONMENT ENVIRONMENT_MODIFICATION FIXTURES_SETUP FAIL_REGULAR_EXPRESSION RESOURCE_LOCK LABELS)
        get_property(_${_key} GLOBAL PROPERTY PRISM_RENDER_CASE_${name}_${_key})
    endforeach()
    _prism_render_case_tool(${_TOOL} _command)
    _add_test(NAME ${name} COMMAND ${_command} ${_ARGS})
    foreach(_key ENVIRONMENT ENVIRONMENT_MODIFICATION FIXTURES_SETUP FAIL_REGULAR_EXPRESSION RESOURCE_LOCK LABELS)
        if(NOT "${_${_key}}" STREQUAL "")
            _set_tests_properties(${name} PROPERTIES ${_key} "${_${_key}}")
        endif()
    endforeach()
    set_property(GLOBAL PROPERTY PRISM_RENDER_CASE_${name}_MATERIALIZED TRUE)
endfunction()

# Whether a case may share a process: CPU only, the standard environment.
function(_prism_render_case_batchable name result)
    set(${result} FALSE PARENT_SCOPE)
    foreach(_key TOOL ARGS ENVIRONMENT ENVIRONMENT_MODIFICATION SEPARATE)
        get_property(_${_key} GLOBAL PROPERTY PRISM_RENDER_CASE_${name}_${_key})
    endforeach()
    get_property(_materialized GLOBAL PROPERTY PRISM_RENDER_CASE_${name}_MATERIALIZED)
    if(_materialized OR _SEPARATE OR _ENVIRONMENT_MODIFICATION OR NOT PRISM_TEST_BATCH OR name MATCHES "_(vulkan|metal)")
        return()
    endif()
    prism_test_matches_gpu_pattern(${name} _gpu)
    if(_gpu)
        return()
    endif()
    set(_cpu FALSE)
    foreach(_entry IN LISTS _ENVIRONMENT)
        if(_entry STREQUAL "PRISM_DEVICE=cpu")
            set(_cpu TRUE)
        elseif(_entry STREQUAL "PRISM_DISABLE_VULKAN=1")
            # CPU only, as the device already is.
        elseif(NOT _entry STREQUAL "" AND NOT _entry IN_LIST _prism_test_environment)
            return()
        endif()
    endforeach()
    if(_TOOL STREQUAL "cli")
        list(FIND _ARGS "--device" _device)
        if(_device LESS 0)
            return()
        endif()
        math(EXPR _device "${_device} + 1")
        list(LENGTH _ARGS _count)
        if(_device GREATER_EQUAL _count)
            return()
        endif()
        list(GET _ARGS ${_device} _device_name)
        if(NOT _device_name STREQUAL "cpu")
            return()
        endif()
    elseif(NOT _cpu)
        return()
    endif()
    set(${result} TRUE PARENT_SCOPE)
endfunction()

# The fixtures the tests of a tier require (smoke or slow; GPU tests left out,
# a CPU run never selects them).
function(_prism_tier_fixtures tier result)
    get_property(_tests DIRECTORY PROPERTY TESTS)
    set(_fixtures "")
    foreach(_test IN LISTS _tests)
        if(tier STREQUAL "smoke")
            if(NOT _test IN_LIST _prism_smoke_tests)
                continue()
            endif()
        else()
            prism_test_is_slow(${_test} _slow)
            if(NOT _slow)
                continue()
            endif()
        endif()
        prism_test_matches_gpu_pattern(${_test} _gpu)
        if(_gpu OR _test MATCHES "_(vulkan|metal)")
            continue()
        endif()
        get_test_property(${_test} FIXTURES_REQUIRED _required)
        if(_required)
            list(APPEND _fixtures ${_required})
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _fixtures)
    set(${result} "${_fixtures}" PARENT_SCOPE)
endfunction()

function(prism_add_render_batches)
    # The runner itself, in a work folder of its own.
    _add_test(NAME prism_render_case_batch_test
        COMMAND prism_render_case_batch_test "${CMAKE_BINARY_DIR}/render_case_batch_test")
    get_property(_cases GLOBAL PROPERTY PRISM_RENDER_CASES)
    _prism_tier_fixtures(smoke _smoke_fixtures)
    _prism_tier_fixtures(slow _slow_fixtures)
    set(_batchable_cases "")
    foreach(_case IN LISTS _cases)
        _prism_render_case_batchable(${_case} _batchable)
        if(_batchable)
            list(APPEND _batchable_cases ${_case})
        else()
            _prism_add_render_case_test(${_case})
        endif()
    endforeach()
    # A CPU render that a GPU test compares against keeps a test of its own:
    # `ctest -L gpu` pulls it in as a fixture setup, and would pull its whole
    # batch.
    prism_collect_gpu_tests(_gpu_tests)
    set(_gpu_fixtures "")
    foreach(_test IN LISTS _gpu_tests)
        get_test_property(${_test} FIXTURES_REQUIRED _required)
        if(_required)
            list(APPEND _gpu_fixtures ${_required})
        endif()
    endforeach()
    set(_group_keys "")
    foreach(_case IN LISTS _batchable_cases)
        get_property(_setup GLOBAL PROPERTY PRISM_RENDER_CASE_${_case}_FIXTURES_SETUP)
        set(_for_gpu FALSE)
        foreach(_fixture IN LISTS _setup)
            if(_fixture IN_LIST _gpu_fixtures)
                set(_for_gpu TRUE)
            endif()
        endforeach()
        if(_for_gpu)
            _prism_add_render_case_test(${_case})
            continue()
        endif()
        foreach(_key TOOL GROUP ENVIRONMENT FIXTURES_SETUP FAIL_REGULAR_EXPRESSION RESOURCE_LOCK LABELS)
            get_property(_${_key} GLOBAL PROPERTY PRISM_RENDER_CASE_${_case}_${_key})
        endforeach()
        # The tiers: named in a tier's list, or setting up a fixture a test of the tier requires.
        set(_tiers "")
        set(_smoke FALSE)
        if(_case IN_LIST _prism_smoke_tests)
            set(_smoke TRUE)
        endif()
        prism_test_is_slow(${_case} _slow)
        foreach(_fixture IN LISTS _FIXTURES_SETUP)
            if(_fixture IN_LIST _smoke_fixtures)
                set(_smoke TRUE)
            endif()
            if(_fixture IN_LIST _slow_fixtures)
                set(_slow TRUE)
            endif()
        endforeach()
        if(_smoke)
            list(APPEND _tiers smoke)
        endif()
        if(_slow)
            list(APPEND _tiers slow)
        endif()
        list(REMOVE_ITEM _ENVIRONMENT "")
        list(JOIN _tiers "_" _tier_name)
        string(MD5 _key "${_TOOL}|${_GROUP}|${_tier_name}|${_ENVIRONMENT}|${_FAIL_REGULAR_EXPRESSION}|${_RESOURCE_LOCK}|${_LABELS}")
        if(NOT _key IN_LIST _group_keys)
            list(APPEND _group_keys ${_key})
            set(_group_${_key}_cases "")
            set(_group_${_key}_tool ${_TOOL})
            set(_group_${_key}_group ${_GROUP})
            set(_group_${_key}_tiers "${_tiers}")
            set(_group_${_key}_tier_name "${_tier_name}")
            set(_group_${_key}_environment "${_ENVIRONMENT}")
            set(_group_${_key}_fail "${_FAIL_REGULAR_EXPRESSION}")
            set(_group_${_key}_lock "${_RESOURCE_LOCK}")
            set(_group_${_key}_labels "${_LABELS}")
        endif()
        list(APPEND _group_${_key}_cases ${_case})
    endforeach()

    set(_prefixes "")
    foreach(_key IN LISTS _group_keys)
        set(_members ${_group_${_key}_cases})
        list(LENGTH _members _count)
        if(_count LESS 3)
            foreach(_case IN LISTS _members)
                _prism_add_render_case_test(${_case})
            endforeach()
            continue()
        endif()
        set(_tool ${_group_${_key}_tool})
        set(_prefix "prism_batch_${_tool}_${_group_${_key}_group}")
        if(_group_${_key}_tier_name)
            string(APPEND _prefix "_${_group_${_key}_tier_name}")
        endif()
        # Batches of near-equal size, none over the cap.
        math(EXPR _batches "(${_count} + ${PRISM_TEST_BATCH_SIZE} - 1) / ${PRISM_TEST_BATCH_SIZE}")
        math(EXPR _last_batch "${_batches} - 1")
        foreach(_batch_index RANGE ${_last_batch})
            math(EXPR _begin "${_count} * ${_batch_index} / ${_batches}")
            math(EXPR _end "${_count} * (${_batch_index} + 1) / ${_batches}")
            math(EXPR _length "${_end} - ${_begin}")
            list(SUBLIST _members ${_begin} ${_length} _batch_cases)
            if(NOT DEFINED _number_${_prefix})
                set(_number_${_prefix} 0)
            endif()
            math(EXPR _number_${_prefix} "${_number_${_prefix}} + 1")
            set(_batch "${_prefix}_${_number_${_prefix}}")

            set(_entries "")
            set(_fixtures "")
            foreach(_case IN LISTS _batch_cases)
                get_property(_args GLOBAL PROPERTY PRISM_RENDER_CASE_${_case}_ARGS)
                get_property(_setup GLOBAL PROPERTY PRISM_RENDER_CASE_${_case}_FIXTURES_SETUP)
                list(APPEND _fixtures ${_setup})
                _prism_json_string("${_case}" _name_json)
                _prism_json_strings(_args_json ${_args})
                _prism_json_strings(_fail_json ${_group_${_key}_fail})
                list(APPEND _entries "    {\"name\": ${_name_json}, \"args\": ${_args_json}, \"fail\": ${_fail_json}}")
            endforeach()
            list(JOIN _entries ",\n" _entries_text)
            _prism_json_string("${_batch}" _batch_json)
            set(_manifest "${CMAKE_BINARY_DIR}/render_batches/$<CONFIG>/${_batch}.json")
            file(GENERATE OUTPUT "${_manifest}" CONTENT
                "{\n  \"batch\": ${_batch_json},\n  \"tool\": \"${_tool}\",\n  \"cases\": [\n${_entries_text}\n  ]\n}\n")
            set(_runner_options --manifest "${_manifest}"
                --junit "${CMAKE_BINARY_DIR}/render_tests/junit/${_batch}.xml"
                --log-dir "${CMAKE_BINARY_DIR}/render_tests/logs")
            if(_tool STREQUAL "cli")
                _add_test(NAME ${_batch} COMMAND prism_cli_batch ${_runner_options})
            else()
                _add_test(NAME ${_batch} COMMAND prism_hydra_render --batch ${_runner_options})
            endif()
            list(REMOVE_DUPLICATES _fixtures)
            _set_tests_properties(${_batch} PROPERTIES TIMEOUT 1200)
            if(_fixtures)
                _set_tests_properties(${_batch} PROPERTIES FIXTURES_SETUP "${_fixtures}")
            endif()
            if(_group_${_key}_environment)
                _set_tests_properties(${_batch} PROPERTIES ENVIRONMENT "${_group_${_key}_environment}")
            endif()
            if(_group_${_key}_fail)
                _set_tests_properties(${_batch} PROPERTIES FAIL_REGULAR_EXPRESSION "${_group_${_key}_fail}")
            endif()
            if(_group_${_key}_lock)
                _set_tests_properties(${_batch} PROPERTIES RESOURCE_LOCK "${_group_${_key}_lock}")
            endif()
            set(_labels ${_group_${_key}_labels} ${_group_${_key}_tiers})
            if(_labels)
                _set_tests_properties(${_batch} PROPERTIES LABELS "${_labels}")
            endif()
        endforeach()
    endforeach()
endfunction()
