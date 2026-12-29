# The sample scenes and materials, from a repository of their own (tools/fetch_samples.py): scenes/<Name>/<Name>.usda
# and materials/<name>/<name>.mtlx, each with its files. PRISM_SAMPLES names the scenes and PRISM_SAMPLE_MATERIALS the
# materials in external/samples; they are empty when they are not fetched.
set(PRISM_SAMPLES_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/external/samples")
file(GLOB PRISM_SAMPLES CONFIGURE_DEPENDS "${PRISM_SAMPLES_ROOT}/scenes/*/*.usda")
list(TRANSFORM PRISM_SAMPLES REPLACE "^.*/|\\.usda$" "")
file(GLOB PRISM_SAMPLE_MATERIALS CONFIGURE_DEPENDS "${PRISM_SAMPLES_ROOT}/materials/*/*.mtlx")
list(TRANSFORM PRISM_SAMPLE_MATERIALS REPLACE "^.*/|\\.mtlx$" "")
if(NOT PRISM_SAMPLES)
    message(STATUS "Without the sample scenes (tools/fetch_samples.py fetches them)")
endif()
