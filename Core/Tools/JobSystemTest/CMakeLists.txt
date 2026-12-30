add_executable(core_job_system_tests)

target_sources(core_job_system_tests PRIVATE
    JobSystemTest.cpp
)

target_link_libraries(core_job_system_tests PRIVATE
    core_task_runtime
)

if(RTS_BUILD_CORE_EXTRAS)
    target_compile_definitions(core_job_system_tests PRIVATE
        RTS_BUILD_CORE_EXTRAS
    )
endif()

if(IS_VS6_BUILD)
    set_target_properties(core_job_system_tests PROPERTIES
        CXX_STANDARD 98
        CXX_STANDARD_REQUIRED YES
        CXX_EXTENSIONS NO
    )
else()
    set_target_properties(core_job_system_tests PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED YES
        CXX_EXTENSIONS NO
    )
    if(MSVC)
        target_compile_options(core_job_system_tests PRIVATE /EHsc)
    endif()
endif()

if(MINGW)
    target_link_options(core_job_system_tests PRIVATE -mconsole)
endif()

add_test(NAME core_job_system_tests COMMAND core_job_system_tests
    --local-capacity)
set_tests_properties(core_job_system_tests PROPERTIES TIMEOUT 30)

if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND RTS_BUILD_CORE_EXTRAS)
    foreach(_batch IN ITEMS 0 1 10)
        add_test(NAME core_job_system_batch_${_batch} COMMAND core_job_system_tests --job-batch)
        set_tests_properties(core_job_system_batch_${_batch} PROPERTIES
            ENVIRONMENT "RTS_ZH_OPTIMIZATIONS=1;RTS_JOB_BATCH=${_batch}"
            SKIP_RETURN_CODE 77 TIMEOUT 30)
    endforeach()
    add_test(NAME core_job_system_batch_disabled COMMAND core_job_system_tests --job-batch)
    set_tests_properties(core_job_system_batch_disabled PROPERTIES
        ENVIRONMENT "RTS_ZH_OPTIMIZATIONS=0;RTS_JOB_BATCH=1"
        SKIP_RETURN_CODE 77 TIMEOUT 30)
endif()
