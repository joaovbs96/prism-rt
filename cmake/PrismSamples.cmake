# The sample scenes and materials, from a repository of their own (tools/fetch_samples.py): scenes/<Name>/<Name>.usda
# and materials/<name>/<name>.mtlx, each with its files. PRISM_SAMPLES names the scenes and PRISM_SAMPLE_MATERIALS the
# materials in external/samples; they are empty when they are not fetched.
set(PRISM_SAMPLES_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/external/samples")
file(GLOB PRISM_SAMPLES CONFIGURE_DEPENDS "${PRISM_SAMPLES_ROOT}/scenes/*/*.usda")
list(TRANSFORM PRISM_SAMPLES REPLACE "^.*/|\\.usda$" "")
# A material's folder can hold other .mtlx files, which it includes: only the one with the folder's name is a sample.
file(GLOB _prism_sample_mtlx CONFIGURE_DEPENDS "${PRISM_SAMPLES_ROOT}/materials/*/*.mtlx")
set(PRISM_SAMPLE_MATERIALS "")
foreach(_mtlx IN LISTS _prism_sample_mtlx)
    if(_mtlx MATCHES "/([^/]+)/([^/]+)\\.mtlx$" AND CMAKE_MATCH_1 STREQUAL CMAKE_MATCH_2)
        list(APPEND PRISM_SAMPLE_MATERIALS "${CMAKE_MATCH_1}")
    endif()
endforeach()
if(NOT PRISM_SAMPLES)
    message(STATUS "Without the sample scenes (tools/fetch_samples.py fetches them)")
endif()
