add_executable(core_frame_timing_diagnostics_test FrameTimingDiagnosticsTest.cpp)
target_include_directories(core_frame_timing_diagnostics_test PRIVATE
    "${CMAKE_SOURCE_DIR}/Core/Libraries/Include")
target_compile_features(core_frame_timing_diagnostics_test PRIVATE cxx_std_20)
add_test(NAME core_frame_timing_diagnostics_test COMMAND core_frame_timing_diagnostics_test)
set_tests_properties(core_frame_timing_diagnostics_test PROPERTIES TIMEOUT 30)

add_executable(core_frame_timing_diagnostics_owner_test FrameTimingDiagnosticsOwnerTest.cpp)
target_include_directories(core_frame_timing_diagnostics_owner_test PRIVATE
    "${CMAKE_SOURCE_DIR}/Core/Libraries/Include")
target_compile_features(core_frame_timing_diagnostics_owner_test PRIVATE cxx_std_20)
add_test(NAME core_frame_timing_diagnostics_owner_test COMMAND core_frame_timing_diagnostics_owner_test)
set_tests_properties(core_frame_timing_diagnostics_owner_test PROPERTIES TIMEOUT 30)

add_executable(core_frame_timing_render_owner_test FrameTimingRenderOwnerTest.cpp)
target_include_directories(core_frame_timing_render_owner_test PRIVATE
    "${CMAKE_SOURCE_DIR}/Core/Libraries/Include")
target_compile_features(core_frame_timing_render_owner_test PRIVATE cxx_std_20)
add_test(NAME core_frame_timing_render_owner_test COMMAND core_frame_timing_render_owner_test)
set_tests_properties(core_frame_timing_render_owner_test PROPERTIES TIMEOUT 30)

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    add_executable(core_rigid_metrics_csv_test RigidMetricsCsvTest.cpp)
    target_include_directories(core_rigid_metrics_csv_test PRIVATE
        "${CMAKE_SOURCE_DIR}/Core/Libraries/Include")
    target_compile_features(core_rigid_metrics_csv_test PRIVATE cxx_std_20)
    add_test(NAME core_rigid_metrics_csv_test COMMAND core_rigid_metrics_csv_test)
    set_tests_properties(core_rigid_metrics_csv_test PROPERTIES TIMEOUT 30)

    add_executable(core_skirmish_cadence_tests SkirmishCadenceTest.cpp)
    target_include_directories(core_skirmish_cadence_tests PRIVATE
        "${CMAKE_SOURCE_DIR}/Core/Libraries/Include")
    target_compile_features(core_skirmish_cadence_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(core_skirmish_cadence_tests PRIVATE /UNDEBUG)
    else()
        target_compile_options(core_skirmish_cadence_tests PRIVATE -UNDEBUG)
    endif()
    add_test(NAME core_skirmish_cadence_tests COMMAND core_skirmish_cadence_tests)
    set_tests_properties(core_skirmish_cadence_tests PROPERTIES TIMEOUT 30)
endif()
