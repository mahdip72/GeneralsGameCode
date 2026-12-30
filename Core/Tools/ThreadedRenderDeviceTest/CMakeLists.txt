add_executable(core_threaded_render_device_tests ThreadedRenderDeviceTest.cpp)
target_link_libraries(core_threaded_render_device_tests PRIVATE core_renderer core_task_runtime)
target_include_directories(core_threaded_render_device_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../Libraries/Source/Renderer")
set_target_properties(core_threaded_render_device_tests PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)
add_test(NAME core_threaded_render_device_tests COMMAND core_threaded_render_device_tests)
set_tests_properties(core_threaded_render_device_tests PROPERTIES TIMEOUT 30)
if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    foreach(value IN ITEMS 1 0 10 no_title)
        set(lane_setting "${value}")
        if(value STREQUAL "no_title")
            set(lane_setting 1)
        endif()
        add_test(NAME core_threaded_render_packet_lane_${value}
            COMMAND core_threaded_render_device_tests --packet-lane ${value})
        set_tests_properties(core_threaded_render_packet_lane_${value} PROPERTIES
            TIMEOUT 30 SKIP_RETURN_CODE 77 ENVIRONMENT "RTS_ZH_OPTIMIZATIONS=1;RTS_PACKET_LANE=${lane_setting}"
            LABELS "renderer;native;mesh")
    endforeach()
    # Exercise a fresh title selection as well as explicit suite opt-out.
    # In the latter case even RTS_PACKET_LANE=1 still needs the title gate.
    foreach(mode IN ITEMS defaults opt_out)
        add_test(NAME core_threaded_render_packet_lane_${mode}
            COMMAND core_threaded_render_device_tests --packet-lane ${mode})
        set_tests_properties(core_threaded_render_packet_lane_${mode} PROPERTIES
            TIMEOUT 30 SKIP_RETURN_CODE 77 LABELS "renderer;native;mesh;defaults"
            ENVIRONMENT_MODIFICATION "RTS_SORTED_DEFER=unset:")
    endforeach()
    set_property(TEST core_threaded_render_packet_lane_defaults APPEND PROPERTY
        ENVIRONMENT_MODIFICATION "RTS_ZH_OPTIMIZATIONS=unset:" "RTS_PACKET_LANE=unset:")
    set_tests_properties(core_threaded_render_packet_lane_opt_out PROPERTIES
        ENVIRONMENT "RTS_ZH_OPTIMIZATIONS=0;RTS_PACKET_LANE=1")
    foreach(mode IN ITEMS defaults opt_out)
        add_test(NAME core_threaded_render_instance_writer_${mode}
            COMMAND core_threaded_render_device_tests --instance-writer ${mode})
        set_tests_properties(core_threaded_render_instance_writer_${mode} PROPERTIES
            TIMEOUT 30 SKIP_RETURN_CODE 77 LABELS "renderer;native;defaults")
    endforeach()
    set_tests_properties(core_threaded_render_instance_writer_defaults PROPERTIES
        ENVIRONMENT_MODIFICATION "RTS_ZH_OPTIMIZATIONS=unset:")
    set_tests_properties(core_threaded_render_instance_writer_opt_out PROPERTIES
        ENVIRONMENT "RTS_ZH_OPTIMIZATIONS=0")
    add_test(NAME core_threaded_render_pipeline_stall_trace_tests
        COMMAND core_threaded_render_device_tests --pipeline-stall-trace)
    set_tests_properties(core_threaded_render_pipeline_stall_trace_tests PROPERTIES TIMEOUT 30)
endif()

add_executable(core_threaded_render_device_native_tests ThreadedRenderDeviceNativeTest.cpp)
target_link_libraries(core_threaded_render_device_native_tests PRIVATE core_renderer core_task_runtime user32)
set_target_properties(core_threaded_render_device_native_tests PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)
add_test(NAME core_threaded_render_device_native_tests COMMAND core_threaded_render_device_native_tests)
set_tests_properties(core_threaded_render_device_native_tests PROPERTIES TIMEOUT 60)
