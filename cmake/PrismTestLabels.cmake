# Labels (cpu or gpu), the GPU resource lock and the default time limit of
# every test. Included from the top-level CMakeLists.txt after all tests.

# The GPU name patterns and the smoke and slow lists are in
# cmake/PrismTestLists.cmake (the render batches read them too).
get_property(_prism_tests DIRECTORY PROPERTY TESTS)
# The GPU tests (cmake/PrismTestLists.cmake): labelled gpu, selecting a GPU
# device, named by a GPU pattern, or requiring a fixture a GPU test sets up.
prism_collect_gpu_tests(_prism_gpu_tests)
foreach(_test IN LISTS _prism_tests)
    # Renders have no time limit of their own (prism_hydra_render waits for
    # convergence): every test gets one.
    get_test_property(${_test} TIMEOUT _prism_timeout)
    if(NOT _prism_timeout)
        set_tests_properties(${_test} PROPERTIES TIMEOUT 600)
    endif()
    # Appended: some tests carry another label too (python).
    if(_test IN_LIST _prism_gpu_tests)
        get_test_property(${_test} LABELS _prism_labels)
        if(NOT "gpu" IN_LIST _prism_labels)
            set_property(TEST ${_test} APPEND PROPERTY LABELS gpu)
        endif()
        # The shader compile parts only run DXC and create no device: gpu
        # label, no lock, so they may run beside GPU work.
        if(NOT _test MATCHES "^prism_gpu_shader_compile_")
            set_tests_properties(${_test} PROPERTIES RESOURCE_LOCK gpu)
        endif()
    else()
        set_property(TEST ${_test} APPEND PROPERTY LABELS cpu)
    endif()
endforeach()
# The tiers (smoke, slow). Render batches carry their tier's label already.
foreach(_test IN LISTS _prism_tests)
    if(_test IN_LIST _prism_smoke_tests)
        set_property(TEST ${_test} APPEND PROPERTY LABELS smoke)
    endif()
    prism_test_is_slow(${_test} _prism_slow)
    if(_prism_slow)
        set_property(TEST ${_test} APPEND PROPERTY LABELS slow)
    endif()
endforeach()

# Tests that share a cache folder of their own (a warm cache for a group of
# renders) never run at the same time: they hold a lock named after it. The
# build tree's shared test cache needs none; it is made for concurrent
# processes. tools/check_test_isolation.py (prism_test_isolation_test)
# checks this and the tests' outputs.
foreach(_test IN LISTS _prism_tests)
    get_test_property(${_test} ENVIRONMENT _prism_environment)
    if(_prism_environment MATCHES "(^|;)PRISM_CACHE_DIR=([^;]+)")
        set(_prism_cache "${CMAKE_MATCH_2}")
        if(NOT _prism_cache STREQUAL "${CMAKE_BINARY_DIR}/test-cache")
            file(RELATIVE_PATH _prism_cache "${CMAKE_BINARY_DIR}" "${_prism_cache}")
            set_property(TEST ${_test} APPEND PROPERTY RESOURCE_LOCK "cache:${_prism_cache}")
        endif()
    endif()
endforeach()

# Every test that names a GPU device must be labelled gpu: a missing pattern
# would let `ctest -LE gpu` open the device. Tests that name "metal" as a
# material, not the device, are the only exceptions.
set(_prism_gpu_name_exceptions
    "^prism_mis_density_mis_rough_metal(_dome)?_(reference|cpu_render|cpu_match)$")
set(_prism_unlabelled_gpu_tests "")
foreach(_test IN LISTS _prism_tests)
    if(NOT _test MATCHES "_(vulkan|metal)")
        continue()
    endif()
    # Some tests set the label where they are added.
    get_test_property(${_test} LABELS _prism_labels)
    if("gpu" IN_LIST _prism_labels)
        continue()
    endif()
    set(_prism_excepted FALSE)
    foreach(_pattern IN LISTS _prism_gpu_name_exceptions)
        if(_test MATCHES "${_pattern}")
            set(_prism_excepted TRUE)
        endif()
    endforeach()
    if(NOT _prism_excepted)
        list(APPEND _prism_unlabelled_gpu_tests ${_test})
    endif()
endforeach()
# And every GPU test holds the lock (but the shader compiles) and has no cpu
# label: `ctest -L cpu` must not open the device either.
foreach(_test IN LISTS _prism_gpu_tests)
    get_test_property(${_test} LABELS _prism_labels)
    get_test_property(${_test} RESOURCE_LOCK _prism_lock)
    if("cpu" IN_LIST _prism_labels OR
       (NOT "gpu" IN_LIST _prism_lock AND NOT _test MATCHES "^prism_gpu_shader_compile_"))
        list(APPEND _prism_unlabelled_gpu_tests ${_test})
    endif()
endforeach()
if(_prism_unlabelled_gpu_tests)
    list(JOIN _prism_unlabelled_gpu_tests "\n  " _prism_unlabelled_text)
    message(FATAL_ERROR "Tests naming vulkan or metal without the gpu label, or GPU tests with the cpu "
                        "label or without RESOURCE_LOCK gpu (add a pattern to _prism_gpu_test_patterns "
                        "in cmake/PrismTestLabels.cmake):\n  ${_prism_unlabelled_text}")
endif()
