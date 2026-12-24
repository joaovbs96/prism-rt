# What every test starts from: a cache directory of the tests' own, never the
# user's, and the box pixel filter.

# Gives each test of the current directory that names no cache directory in its
# ENVIRONMENT the build tree's shared one. A test that names its own (to run
# cold, or to test the cache itself) keeps it. Call it after the directory's
# last add_test: tests of other directories are not seen.
function(prism_isolate_test_caches)
    get_property(_tests DIRECTORY PROPERTY TESTS)
    foreach(_test IN LISTS _tests)
        get_test_property(${_test} ENVIRONMENT _env)
        if(NOT "${_env}" MATCHES "(^|;)PRISM_CACHE_DIR=")
            set_property(TEST ${_test} APPEND PROPERTY ENVIRONMENT
                "PRISM_CACHE_DIR=${CMAKE_BINARY_DIR}/test-cache")
        endif()
    endforeach()
endfunction()

# Gives each test of the current directory the box pixel filter, so that images
# and expected values do not follow the default one. A test that names
# PRISM_PIXEL_FILTER in its ENVIRONMENT keeps it: empty is the default filter.
function(prism_pin_test_pixel_filter)
    get_property(_tests DIRECTORY PROPERTY TESTS)
    foreach(_test IN LISTS _tests)
        get_test_property(${_test} ENVIRONMENT _env)
        if(NOT "${_env}" MATCHES "(^|;)PRISM_PIXEL_FILTER=")
            set_property(TEST ${_test} APPEND PROPERTY ENVIRONMENT "PRISM_PIXEL_FILTER=box")
        endif()
    endforeach()
endfunction()
