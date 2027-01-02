# The self-test's step time limit, with one step delayed: a hung step ends the
# process, a slow one inside its limit passes.
# -DPRISMRT=<exe> -DMODE=hang|slow -DOUTPUT=<file>
if(MODE STREQUAL "hang")
    set(ENV{PRISM_TEST_SELF_TEST_SLOW_STEP} "materials,600,5")
    set(expected_exit 1)
else()
    set(ENV{PRISM_TEST_SELF_TEST_SLOW_STEP} "materials,8,10")
    set(expected_exit 0)
endif()
file(REMOVE "${OUTPUT}")
# The timeout also catches a process that is not ended.
execute_process(COMMAND "${PRISMRT}" --self-test "${OUTPUT}"
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 500)
if(NOT EXISTS "${OUTPUT}")
    message(FATAL_ERROR "no report, exit ${result}:\n${out}\n${err}")
endif()
file(READ "${OUTPUT}" content)
if(NOT result STREQUAL "${expected_exit}")
    message(FATAL_ERROR "exit ${result}:\n${out}\n${err}\n${content}")
endif()
if(MODE STREQUAL "hang")
    if(NOT content MATCHES "did not finish[^\n]*cpu materials"
            OR NOT content MATCHES "no result within the time limit"
            OR content MATCHES "cpu denoise")
        message(FATAL_ERROR "report:\n${content}")
    endif()
elseif(NOT content MATCHES "passed[^\n]*cpu materials" OR NOT content MATCHES "Result: passed")
    message(FATAL_ERROR "report:\n${content}")
endif()
