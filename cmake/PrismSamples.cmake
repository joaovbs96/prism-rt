# The sample scenes, from a repository of their own (tools/fetch_samples.py): scenes/<Name>/<Name>.usda and its files.
# PRISM_SAMPLES names the scenes in external/samples/scenes; it is empty when they are not fetched.
set(PRISM_SAMPLES_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/external/samples")
file(GLOB PRISM_SAMPLES CONFIGURE_DEPENDS "${PRISM_SAMPLES_ROOT}/scenes/*/*.usda")
list(TRANSFORM PRISM_SAMPLES REPLACE "^.*/|\\.usda$" "")
if(NOT PRISM_SAMPLES)
    message(STATUS "Without the sample scenes (tools/fetch_samples.py fetches them)")
endif()
