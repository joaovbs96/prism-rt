# For the tests of --device auto on a GPU: a Vulkan driver that runs on the processor
# counts as one, so that they also run where it is the only one. All drivers stay
# selected, so a GPU still comes first; a choice of the environment is kept.
if("$ENV{VK_DRIVER_FILES}$ENV{VK_ICD_FILENAMES}$ENV{VK_LOADER_DRIVERS_SELECT}" STREQUAL "")
    set(ENV{VK_LOADER_DRIVERS_SELECT} "*")
endif()
