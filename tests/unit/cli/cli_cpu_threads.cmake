# --cpu-reserved-threads and --cpu-worker-priority, their environment variables and
# prism:device:cpuReservedThreads and cpuWorkerPriority of a RenderSettings prim: the size and the
# priority of the arena a render ran in, from the [PrismProfile] line. Flag > RenderSettings prim >
# environment; with none of them a render has every thread. The image is always the same.
# -DPRISMRT=<exe> -DSCENE=<scene with /World/Camera> -DOUTPUT=<dir> [-DCOMPARE=<prism_compare_images>]
file(REMOVE_RECURSE "${OUTPUT}")
file(MAKE_DIRECTORY "${OUTPUT}")
set(authored "${OUTPUT}/authored.usda")
file(WRITE "${authored}" "#usda 1.0
(
    renderSettingsPrimPath = \"/Render/Settings\"
    subLayers = [@${SCENE}@]
)
def Scope \"Render\"
{
    def RenderSettings \"Settings\"
    {
        custom int prism:device:cpuReservedThreads = 2
        custom string prism:device:cpuWorkerPriority = \"below\"
    }
}
")
unset(ENV{PRISM_CPU_RESERVED_THREADS})
unset(ENV{PRISM_CPU_WORKER_PRIORITY})
unset(ENV{PRISM_THREADS})
function(render name scene)
    execute_process(COMMAND "${PRISMRT}" --scene "${scene}" --camera /World/Camera --width 32 --height 24 --spp 2
            --adaptive-threshold 0 --seed 1 --device cpu --no-progress --no-banner --profile ${ARGN}
            --output "${OUTPUT}/${name}.exr"
        RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT result EQUAL 0 OR NOT out MATCHES "\"renderThreads\":([0-9]+),\"renderThreadPriority\":\"([a-z]+)\"")
        message(FATAL_ERROR "the ${name} run exited ${result} or names no render threads:\n${out}\n${err}")
    endif()
    set(threads ${CMAKE_MATCH_1} PARENT_SCOPE)
    set(priority ${CMAKE_MATCH_2} PARENT_SCOPE)
endfunction()
function(expect name reserved wanted)
    math(EXPR left "${all} - ${reserved}")
    if(left LESS 1)
        set(left 1)
    endif()
    if(NOT threads EQUAL left OR NOT priority STREQUAL wanted)
        message(FATAL_ERROR "the ${name} run had ${threads} threads at ${priority} priority, expected ${left} at ${wanted}")
    endif()
    if(COMPARE)
        execute_process(COMMAND "${COMPARE}" "${OUTPUT}/default.exr" "${OUTPUT}/${name}.exr" --exact
            RESULT_VARIABLE same OUTPUT_VARIABLE out ERROR_VARIABLE err)
        if(NOT same EQUAL 0)
            message(FATAL_ERROR "the ${name} image differs from the default's:\n${out}\n${err}")
        endif()
    endif()
endfunction()

cmake_host_system_information(RESULT hardware QUERY NUMBER_OF_LOGICAL_CORES)
render(default "${SCENE}")
set(all ${threads})
expect(default 0 normal)
if(all LESS 2 AND hardware GREATER 1)
    # A process that may use one processor only (a container) has no thread to leave free.
    message(STATUS "prism_cli_cpu_threads skipped: a render without settings had ${all} of ${hardware} threads")
    return()
endif()
render(flag "${SCENE}" --cpu-reserved-threads 1 --cpu-worker-priority below)
expect(flag 1 below)
render(at_least_one "${SCENE}" --cpu-reserved-threads 1024)
expect(at_least_one 1024 normal)
render(settings "${authored}")
expect(settings 2 below)
set(ENV{PRISM_CPU_RESERVED_THREADS} 3)
render(environment "${SCENE}")
expect(environment 3 normal)
set(ENV{PRISM_CPU_WORKER_PRIORITY} normal)
render(settings_over_environment "${authored}")
expect(settings_over_environment 2 below)
render(flag_over_all "${authored}" --cpu-reserved-threads 0 --cpu-worker-priority normal)
expect(flag_over_all 0 normal)
