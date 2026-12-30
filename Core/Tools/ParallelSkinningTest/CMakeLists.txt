add_executable(core_parallel_skinning_portable_tests ParallelSkinningPortableTest.cpp)
target_link_libraries(core_parallel_skinning_portable_tests PRIVATE core_task_runtime)
set(_skinning_test_targets core_parallel_skinning_portable_tests)

if(WIN32)
    # The production WWMath oracle pulls the Windows-only WWLib PCH. Keep the
    # separate POD fixture above available for device-free Unix validation.
    add_executable(core_parallel_skinning_tests ParallelSkinningTest.cpp)
    target_include_directories(core_parallel_skinning_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas
    )
    target_link_libraries(core_parallel_skinning_tests PRIVATE
        core_task_runtime
        core_wwmath
        core_wwlib
        core_wwdebug
        core_wwstub
        corei_always
        winmm
    )
    list(APPEND _skinning_test_targets core_parallel_skinning_tests)
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        include("${CMAKE_SOURCE_DIR}/cmake/native-skin-stream.cmake")
        rts_add_native_skin_stream(core_parallel_skinning_tests ParallelSkinningTest.cpp)
        rts_native_target_architecture_is_amd64(_pose_amd64 _pose_reason)
        if(RTS_BUILD_ZEROHOUR AND _pose_amd64 AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
            include("${CMAKE_SOURCE_DIR}/cmake/native-pose-wide.cmake")
            rts_add_native_pose_wide(core_parallel_skinning_tests)
            # Use the real control and visibility handling in pivot.cpp.
            # Its W3D file definitions are title-owned.
            target_include_directories(core_parallel_skinning_tests PRIVATE
                "${CMAKE_SOURCE_DIR}/GeneralsMD/Code/Libraries/Source/WWVegas"
                "${CMAKE_SOURCE_DIR}/GeneralsMD/Code/GameEngineDevice/Include")
            target_compile_definitions(core_parallel_skinning_tests PRIVATE RTS_HAS_SCENE_DEFAULTS)
            foreach(_scenario IN ITEMS tool tool_explicit defaults selected explicit
                    light_off hint_off light_invalid hint_invalid visits_off visits_invalid master_off master_invalid)
                add_test(NAME core_parallel_skinning_scene_defaults_${_scenario}
                    COMMAND core_parallel_skinning_tests --scene-defaults ${_scenario})
                set_tests_properties(core_parallel_skinning_scene_defaults_${_scenario} PROPERTIES
                    SKIP_RETURN_CODE 77 TIMEOUT 30)
            endforeach()
            target_sources(core_parallel_skinning_tests PRIVATE
                "${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas/WW3D2/pivot.cpp")
            foreach(_setting IN ITEMS 0 1 10)
                add_test(NAME core_parallel_skinning_skin_bands_${_setting}
                    COMMAND core_parallel_skinning_tests --skin-groups)
                set_tests_properties(core_parallel_skinning_skin_bands_${_setting} PROPERTIES
                    ENVIRONMENT "RTS_SKIN_STREAM=1;RTS_SKIN_GROUPS=1;RTS_SKIN_PALETTE=0;RTS_SKIN_RUNS=0;RTS_SKIN_BANDS=${_setting}"
                    SKIP_RETURN_CODE 77 TIMEOUT 30)
                add_test(NAME core_parallel_skinning_pose_columns_${_setting}
                    COMMAND core_parallel_skinning_tests --pose-columns)
                set_tests_properties(core_parallel_skinning_pose_columns_${_setting} PROPERTIES
                    ENVIRONMENT "RTS_ANIM_STREAM=1;RTS_POSE_KEYS=1;RTS_POSE_PACK=1;RTS_POSE_COLUMNS=${_setting}"
                    SKIP_RETURN_CODE 77 TIMEOUT 30)
                add_test(NAME core_parallel_skinning_pose_wide_${_setting}
                    COMMAND core_parallel_skinning_tests --pose-wide)
                set_tests_properties(core_parallel_skinning_pose_wide_${_setting} PROPERTIES
                    ENVIRONMENT "RTS_ANIM_STREAM=1;RTS_POSE_KEYS=1;RTS_POSE_PACK=1;RTS_POSE_WIDE=${_setting};RTS_POSE_WORLD=${_setting}"
                    SKIP_RETURN_CODE 77 TIMEOUT 30)
            endforeach()
            add_test(NAME core_parallel_skinning_skin_bands_runs COMMAND core_parallel_skinning_tests --skin-groups)
            set_tests_properties(core_parallel_skinning_skin_bands_runs PROPERTIES
                ENVIRONMENT "RTS_SKIN_STREAM=1;RTS_SKIN_GROUPS=1;RTS_SKIN_PALETTE=0;RTS_SKIN_RUNS=1;RTS_SKIN_BANDS=1"
                SKIP_RETURN_CODE 77 TIMEOUT 30)
            add_test(NAME core_parallel_skinning_skin_bands_palette COMMAND core_parallel_skinning_tests --skin-groups)
            set_tests_properties(core_parallel_skinning_skin_bands_palette PROPERTIES
                ENVIRONMENT "RTS_SKIN_STREAM=1;RTS_SKIN_GROUPS=1;RTS_SKIN_PALETTE=1;RTS_SKIN_RUNS=0;RTS_SKIN_BANDS=1"
                SKIP_RETURN_CODE 77 TIMEOUT 30)
            add_test(NAME core_parallel_skinning_skin_bands_tool COMMAND core_parallel_skinning_tests --skin-stream)
            set_tests_properties(core_parallel_skinning_skin_bands_tool PROPERTIES
                ENVIRONMENT "RTS_SKIN_STREAM=1;RTS_SKIN_GROUPS=1;RTS_SKIN_BANDS=1" SKIP_RETURN_CODE 77 TIMEOUT 30)
            # Static option initialization requires a separate process for
            # each admission and competing-writer setting.
            function(add_skin_compact_case name scenario compact stream groups palette runs bands title)
                add_test(NAME core_parallel_skinning_skin_compact_${name}
                    COMMAND core_parallel_skinning_tests --skin-compact ${scenario})
                set_tests_properties(core_parallel_skinning_skin_compact_${name} PROPERTIES
                    ENVIRONMENT "RTS_SKIN_COMPACT=${compact};RTS_SKIN_STREAM=${stream};RTS_SKIN_GROUPS=${groups};RTS_SKIN_PALETTE=${palette};RTS_SKIN_RUNS=${runs};RTS_SKIN_BANDS=${bands};RTS_ZH_OPTIMIZATIONS=${title};RTS_SKIN_COLUMNS=${ARGV9};RTS_SKIN_WARM=${ARGV10}"
                    SKIP_RETURN_CODE 77 TIMEOUT 30)
            endfunction()
            add_skin_compact_case(unset unset "" 1 1 0 0 0 1)
            add_skin_compact_case(default_palette unset "" 1 1 1 0 0 1)
            add_skin_compact_case(default_runs unset "" 1 1 0 1 0 1)
            add_skin_compact_case(default_bands unset "" 1 1 0 0 1 1)
            add_skin_compact_case(disabled native 0 1 1 0 0 0 1)
            add_skin_compact_case(enabled native 1 1 1 0 0 0 1)
            add_skin_compact_case(invalid native 10 1 1 0 0 0 1)
            add_skin_compact_case(ungrouped native 1 1 0 0 0 0 1)
            add_skin_compact_case(groups_only native 1 0 1 0 0 0 1)
            add_skin_compact_case(stream_off native 1 0 0 0 0 0 1)
            add_skin_compact_case(palette native 1 1 1 1 0 0 1)
            add_skin_compact_case(runs native 1 1 1 0 1 0 1)
            add_skin_compact_case(bands native 1 1 1 0 0 1 1)
            add_skin_compact_case(tool tool 1 1 1 0 0 0 1)
            add_skin_compact_case(optout optout 1 1 1 0 0 0 0)
            add_skin_compact_case(columns unset "" 1 1 0 0 0 1 1)
            add_skin_compact_case(columns_invalid native 1 1 1 0 0 0 1 10)
            add_skin_compact_case(columns_disabled native 0 1 1 0 0 0 1 1)
            add_skin_compact_case(columns_bands native 1 1 1 0 0 1 1 1)
            add_skin_compact_case(columns_tool tool 1 1 1 0 0 0 1 1)
            add_skin_compact_case(columns_optout optout 1 1 1 0 0 0 0 1)
            add_skin_compact_case(warm unset "" 1 1 0 0 0 1 0 1)
            add_skin_compact_case(warm_invalid native 1 1 1 0 0 0 1 0 10)
            add_skin_compact_case(warm_disabled native 0 1 1 0 0 0 1 0 1)
            add_skin_compact_case(warm_columns native 1 1 1 0 0 0 1 1 1)
            add_skin_compact_case(warm_bands native 1 1 1 0 0 1 1 0 1)
            add_skin_compact_case(warm_tool tool 1 1 1 0 0 0 1 0 1)
            add_skin_compact_case(warm_optout optout 1 1 1 0 0 0 0 0 1)
            add_test(NAME core_parallel_skinning_skin_interleaved_full COMMAND core_parallel_skinning_tests --skin-groups)
            set_tests_properties(core_parallel_skinning_skin_interleaved_full PROPERTIES
                ENVIRONMENT "RTS_SKIN_COMPACT=0;RTS_SKIN_STREAM=1;RTS_SKIN_GROUPS=1;RTS_SKIN_PALETTE=0;RTS_SKIN_RUNS=0;RTS_SKIN_BANDS=0"
                SKIP_RETURN_CODE 77 TIMEOUT 30)
            add_test(NAME core_parallel_skinning_skin_compact_full COMMAND core_parallel_skinning_tests --skin-groups)
            set_tests_properties(core_parallel_skinning_skin_compact_full PROPERTIES
                ENVIRONMENT "RTS_SKIN_COMPACT=1;RTS_SKIN_STREAM=1;RTS_SKIN_GROUPS=1;RTS_SKIN_PALETTE=0;RTS_SKIN_RUNS=0;RTS_SKIN_BANDS=0"
                SKIP_RETURN_CODE 77 TIMEOUT 30)
            add_test(NAME core_parallel_skinning_pose_wide_world COMMAND core_parallel_skinning_tests --pose-wide)
            set_tests_properties(core_parallel_skinning_pose_wide_world PROPERTIES
                ENVIRONMENT "RTS_ANIM_STREAM=1;RTS_POSE_KEYS=1;RTS_POSE_PACK=1;RTS_POSE_WIDE=0;RTS_POSE_WORLD=1"
                SKIP_RETURN_CODE 77 TIMEOUT 30)
            add_test(NAME core_parallel_skinning_pose_wide_rows COMMAND core_parallel_skinning_tests --pose-wide)
            set_tests_properties(core_parallel_skinning_pose_wide_rows PROPERTIES
                ENVIRONMENT "RTS_ANIM_STREAM=1;RTS_POSE_KEYS=1;RTS_POSE_PACK=1;RTS_POSE_WORLD=1;RTS_POSE_ROWS=1"
                SKIP_RETURN_CODE 77 TIMEOUT 30)
            add_test(NAME core_parallel_skinning_pose_wide_sample COMMAND core_parallel_skinning_tests --pose-wide)
            set_tests_properties(core_parallel_skinning_pose_wide_sample PROPERTIES
                ENVIRONMENT "RTS_ANIM_STREAM=1;RTS_POSE_KEYS=1;RTS_POSE_PACK=1;RTS_POSE_WIDE=1;RTS_POSE_WORLD=0"
                SKIP_RETURN_CODE 77 TIMEOUT 30)
        endif()
        if(_pose_amd64)
            foreach(_hint IN ITEMS 0 1 2 10)
                add_test(NAME core_parallel_skinning_bone_hint_${_hint}
                    COMMAND core_parallel_skinning_tests --bone-pilot)
                set_tests_properties(core_parallel_skinning_bone_hint_${_hint} PROPERTIES
                    ENVIRONMENT "RTS_BONES_HINT=${_hint};RTS_BONES_STABLE=1;RTS_BONES_TRACE=0"
                    SKIP_RETURN_CODE 77 TIMEOUT 30)
            endforeach()
        endif()
        foreach(_scenario IN ITEMS tool tool_explicit defaults selected optout invalid_title override disabled invalid)
            add_test(NAME core_parallel_skinning_startup_${_scenario}
                COMMAND core_parallel_skinning_tests --pose-defaults ${_scenario})
            set_tests_properties(core_parallel_skinning_startup_${_scenario} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
        endforeach()
        foreach(_setting IN ITEMS 0 1 10)
            add_test(NAME core_parallel_skinning_skin_runs_${_setting} COMMAND core_parallel_skinning_tests --skin-groups)
            set_tests_properties(core_parallel_skinning_skin_runs_${_setting} PROPERTIES
                ENVIRONMENT "RTS_SKIN_STREAM=1;RTS_SKIN_GROUPS=1;RTS_SKIN_PALETTE=0;RTS_SKIN_RUNS=${_setting}" SKIP_RETURN_CODE 77 TIMEOUT 30)
            add_test(NAME core_parallel_skinning_skin_palette_${_setting} COMMAND core_parallel_skinning_tests --skin-groups)
            set_tests_properties(core_parallel_skinning_skin_palette_${_setting} PROPERTIES
                ENVIRONMENT "RTS_SKIN_STREAM=1;RTS_SKIN_GROUPS=1;RTS_SKIN_PALETTE=${_setting}" SKIP_RETURN_CODE 77 TIMEOUT 30)
            add_test(NAME core_parallel_skinning_pose_equal_${_setting} COMMAND core_parallel_skinning_tests --pose-equal)
            set_tests_properties(core_parallel_skinning_pose_equal_${_setting} PROPERTIES
                ENVIRONMENT "RTS_SKIN_STREAM=1;RTS_SKIN_GROUPS=1;RTS_POSE_EQUAL=${_setting};RTS_BASE_WALK=${_setting}" SKIP_RETURN_CODE 77 TIMEOUT 30)
            add_test(NAME core_parallel_skinning_pivot_page_${_setting} COMMAND core_parallel_skinning_tests --pose-page)
            set_tests_properties(core_parallel_skinning_pivot_page_${_setting} PROPERTIES
                ENVIRONMENT "RTS_ANIM_STREAM=1;RTS_POSE_KEYS=1;RTS_POSE_LANES=1;RTS_POSE_PACK=1;RTS_POSE_PAGE=1;RTS_PIVOT_PAGE=${_setting}" SKIP_RETURN_CODE 77 TIMEOUT 30)
            add_test(NAME core_parallel_skinning_pose_page_${_setting} COMMAND core_parallel_skinning_tests --pose-page)
            set_tests_properties(core_parallel_skinning_pose_page_${_setting} PROPERTIES
                ENVIRONMENT "RTS_ANIM_STREAM=1;RTS_POSE_KEYS=1;RTS_POSE_LANES=1;RTS_POSE_PACK=1;RTS_POSE_PAGE=${_setting}" SKIP_RETURN_CODE 77 TIMEOUT 30)
            add_test(NAME core_parallel_skinning_skin_groups_${_setting} COMMAND core_parallel_skinning_tests --skin-groups)
            set_tests_properties(core_parallel_skinning_skin_groups_${_setting} PROPERTIES
                ENVIRONMENT "RTS_SKIN_STREAM=1;RTS_SKIN_GROUPS=${_setting}" SKIP_RETURN_CODE 77 TIMEOUT 30)
            add_test(NAME core_parallel_skinning_pose_pack_${_setting} COMMAND core_parallel_skinning_tests --pose-pack)
            set_tests_properties(core_parallel_skinning_pose_pack_${_setting} PROPERTIES
                ENVIRONMENT "RTS_ANIM_STREAM=1;RTS_POSE_KEYS=1;RTS_POSE_LANES=1;RTS_POSE_PACK=${_setting}" SKIP_RETURN_CODE 77 TIMEOUT 30)
            add_test(NAME core_parallel_skinning_pose_rows_${_setting} COMMAND core_parallel_skinning_tests --pose-rows)
            set_tests_properties(core_parallel_skinning_pose_rows_${_setting} PROPERTIES
                ENVIRONMENT "RTS_VISIT_STREAM=1;RTS_POSE_ROWS=${_setting};RTS_POSE_HINT=${_setting}" SKIP_RETURN_CODE 77 TIMEOUT 30)
            add_test(NAME core_parallel_skinning_mesh_visit_${_setting} COMMAND core_parallel_skinning_tests --mesh-visit)
            set_tests_properties(core_parallel_skinning_mesh_visit_${_setting} PROPERTIES
                ENVIRONMENT "RTS_MESH_VISIT=${_setting};RTS_POSE_VISIT=0" SKIP_RETURN_CODE 77 TIMEOUT 30)
            add_test(NAME core_parallel_skinning_stream_${_setting} COMMAND core_parallel_skinning_tests --skin-stream)
            set_tests_properties(core_parallel_skinning_stream_${_setting} PROPERTIES
                ENVIRONMENT "RTS_SKIN_STREAM=${_setting}" SKIP_RETURN_CODE 77 TIMEOUT 30)
        endforeach()
        add_test(NAME core_parallel_skinning_pose_rows_only COMMAND core_parallel_skinning_tests --pose-rows)
        set_tests_properties(core_parallel_skinning_pose_rows_only PROPERTIES
            ENVIRONMENT "RTS_VISIT_STREAM=0;RTS_POSE_ROWS=1;RTS_POSE_HINT=1" SKIP_RETURN_CODE 77 TIMEOUT 30)
        foreach(_setting IN ITEMS 0 1 10)
            add_test(NAME core_parallel_skinning_skin_ahead_${_setting} COMMAND core_parallel_skinning_tests --skin-ahead)
            set_tests_properties(core_parallel_skinning_skin_ahead_${_setting} PROPERTIES
                ENVIRONMENT "RTS_SKIN_AHEAD=${_setting};RTS_SKIN_STREAM=0;RTS_SKIN_GROUPS=0;RTS_POSE_PAGE=0"
                SKIP_RETURN_CODE 77 TIMEOUT 30)
        endforeach()
        add_test(NAME core_parallel_skinning_skin_groups_only COMMAND core_parallel_skinning_tests --skin-groups)
        add_test(NAME core_parallel_skinning_skin_palette_ungrouped COMMAND core_parallel_skinning_tests --skin-groups)
        set_tests_properties(core_parallel_skinning_skin_palette_ungrouped PROPERTIES
            ENVIRONMENT "RTS_SKIN_STREAM=1;RTS_SKIN_GROUPS=0;RTS_SKIN_PALETTE=1;RTS_SKIN_RUNS=1;RTS_SKIN_WINDOW=1" SKIP_RETURN_CODE 77 TIMEOUT 30)
        add_test(NAME core_parallel_skinning_skin_runs_palette COMMAND core_parallel_skinning_tests --skin-groups)
        set_tests_properties(core_parallel_skinning_skin_runs_palette PROPERTIES
            ENVIRONMENT "RTS_SKIN_STREAM=1;RTS_SKIN_GROUPS=1;RTS_SKIN_PALETTE=1;RTS_SKIN_RUNS=1" SKIP_RETURN_CODE 77 TIMEOUT 30)
        foreach(_setting IN ITEMS 0 1 10)
            add_test(NAME core_parallel_skinning_skin_window_${_setting} COMMAND core_parallel_skinning_tests --skin-groups)
            set_tests_properties(core_parallel_skinning_skin_window_${_setting} PROPERTIES
                ENVIRONMENT "RTS_SKIN_STREAM=1;RTS_SKIN_GROUPS=1;RTS_SKIN_WINDOW=${_setting}" SKIP_RETURN_CODE 77 TIMEOUT 30)
        endforeach()
        add_test(NAME core_parallel_skinning_pose_page_pairs COMMAND core_parallel_skinning_tests --pose-page)
        set_tests_properties(core_parallel_skinning_pose_page_pairs PROPERTIES
            ENVIRONMENT "RTS_ANIM_STREAM=1;RTS_POSE_KEYS=1;RTS_POSE_LANES=1;RTS_POSE_PACK=0;RTS_POSE_PAGE=1" SKIP_RETURN_CODE 77 TIMEOUT 30)
        set_tests_properties(core_parallel_skinning_skin_groups_only PROPERTIES
            ENVIRONMENT "RTS_SKIN_STREAM=0;RTS_SKIN_GROUPS=1" SKIP_RETURN_CODE 77 TIMEOUT 30)
        add_test(NAME core_parallel_skinning_anim_stream COMMAND core_parallel_skinning_tests --anim-stream)
        set_tests_properties(core_parallel_skinning_anim_stream PROPERTIES
            ENVIRONMENT "RTS_ANIM_STREAM=1;RTS_POSE_LANES=0" SKIP_RETURN_CODE 77 TIMEOUT 30)
        foreach(_setting IN ITEMS 1 10)
            add_test(NAME core_parallel_skinning_pose_lanes_${_setting} COMMAND core_parallel_skinning_tests --anim-stream)
            set_tests_properties(core_parallel_skinning_pose_lanes_${_setting} PROPERTIES
                ENVIRONMENT "RTS_ANIM_STREAM=1;RTS_POSE_KEYS=1;RTS_POSE_LANES=${_setting}" SKIP_RETURN_CODE 77 TIMEOUT 30)
        endforeach()
    endif()
endif()

foreach(_skinning_target IN LISTS _skinning_test_targets)
    if(RTS_BUILD_CORE_EXTRAS)
        target_compile_definitions(${_skinning_target} PRIVATE RTS_BUILD_CORE_EXTRAS)
    endif()
    if(IS_VS6_BUILD)
        set_target_properties(${_skinning_target} PROPERTIES CXX_STANDARD 98)
    else()
        set_target_properties(${_skinning_target} PROPERTIES CXX_STANDARD 20)
    endif()
    set_target_properties(${_skinning_target} PROPERTIES
        CXX_STANDARD_REQUIRED YES
        CXX_EXTENSIONS NO
    )
    if(MINGW)
        target_link_options(${_skinning_target} PRIVATE -mconsole)
    endif()
    add_test(NAME ${_skinning_target} COMMAND ${_skinning_target}
        --local-capacity)
    set_tests_properties(${_skinning_target} PROPERTIES TIMEOUT 90)
endforeach()
