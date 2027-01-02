# --self-test does not replace a file that is not a self-test report.
# -DPRISMRT=<exe> -DOUTPUT=<file>
file(WRITE "${OUTPUT}" "#usda 1.0\n")
execute_process(COMMAND "${PRISMRT}" --self-test "${OUTPUT}"
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
file(READ "${OUTPUT}" content)
if(NOT result STREQUAL "1" OR NOT content STREQUAL "#usda 1.0\n" OR NOT out MATCHES "not a self-test report")
    message(FATAL_ERROR "exit ${result}:\n${out}\n${err}\n${content}")
endif()
