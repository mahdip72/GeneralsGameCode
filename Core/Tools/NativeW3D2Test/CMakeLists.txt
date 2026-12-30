add_executable(core_native_w3d2_tests
    NativeW3D2Test.cpp
)

target_link_libraries(core_native_w3d2_tests PRIVATE
    core_ww3d2_native
    core_wwstub
    core_wwdebug
    core_wwlib
    winmm
)

set_target_properties(core_native_w3d2_tests PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)

add_test(NAME core_native_w3d2_tests COMMAND core_native_w3d2_tests)
set_tests_properties(core_native_w3d2_tests PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)

# These cases share the capture path used by the default test.
add_test(NAME core_native_w3d2_shadow_volume_serial
    COMMAND core_native_w3d2_tests --shadow-volume-command-serial)
add_test(NAME core_native_w3d2_shadow_volume_parallel
    COMMAND core_native_w3d2_tests --shadow-volume-command-parallel)
set_tests_properties(
    core_native_w3d2_shadow_volume_serial
    core_native_w3d2_shadow_volume_parallel
    PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE
        LABELS "renderer;native;shadow"
)

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    add_test(NAME core_native_w3d2_emitter_batch COMMAND core_native_w3d2_tests --emitter-batch)
    set_tests_properties(core_native_w3d2_emitter_batch PROPERTIES
        ENVIRONMENT "RTS_EMITTER_BATCH=1"
        TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;sorting")

    add_test(NAME core_native_w3d2_command_stream COMMAND core_native_w3d2_tests --pinned-completion-poll)
    set_tests_properties(core_native_w3d2_command_stream PROPERTIES
        ENVIRONMENT "RTS_COMMAND_STREAM=1"
        TIMEOUT 30 SKIP_RETURN_CODE 77 LABELS "renderer;native;completion;recovery")

    add_test(NAME core_native_w3d2_ready_inline COMMAND core_native_w3d2_tests --pinned-completion-poll)
    set_tests_properties(core_native_w3d2_ready_inline PROPERTIES
        ENVIRONMENT "RTS_COMMAND_STREAM=1;RTS_READY_INLINE=1"
        TIMEOUT 30 SKIP_RETURN_CODE 77 LABELS "renderer;native;completion;recovery")

    # Each process selects the title and immutable environment before owner creation.
    function(add_mesh_lease_case suffix mode mesh owner writer)
        set(name "core_native_w3d2_mesh_lease${suffix}")
        add_test(NAME ${name} COMMAND core_native_w3d2_tests "--mesh-lease-${mode}")
        set(mesh_env "RTS_ZH_OPTIMIZATIONS=1;RTS_COMMAND_STREAM=1;RTS_MESH_STATE_STREAM=${mesh};RTS_OWNER_STREAM=${owner}")
        list(APPEND mesh_env "RTS_MESH_WRITER=${writer}" ${ARGN})
        set_tests_properties(${name} PROPERTIES
            ENVIRONMENT "${mesh_env}"
            TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;mesh")
    endfunction()
    add_mesh_lease_case("" on 1 0 0)
    add_mesh_lease_case(_off off 0 0 0)
    add_mesh_lease_case(_owner owner 0 1 0)
    add_mesh_lease_case(_both both 1 1 0)
    add_mesh_lease_case(_invalid off 10 10 0)
    add_mesh_lease_case(_no_title no-title 1 1 1 RTS_OWNER_VIEW=1)
    add_mesh_lease_case(_writer writer 1 1 1 RTS_OWNER_VIEW=1)
    add_mesh_lease_case(_skin skin 1 1 1 RTS_OWNER_VIEW=1 RTS_WORLD_STREAM=1 RTS_SKIN_SUBMIT=1)
    add_mesh_lease_case(_mapper mapper 1 1 1 RTS_OWNER_VIEW=1 RTS_MAPPER_STREAM=1)
    add_mesh_lease_case(_tread_stream tread-stream 1 1 1 RTS_OWNER_VIEW=1 RTS_MAPPER_STREAM=1 RTS_TREAD_STREAM=1)
    foreach(writes IN ITEMS 1 0 10)
        add_mesh_lease_case(_map_writes_${writes} mapper 1 1 1 RTS_OWNER_VIEW=1
            RTS_MAPPER_STREAM=1 RTS_MAP_WRITES=${writes} RTS_TYPED_STATE=0)
    endforeach()
    add_mesh_lease_case(_map_writes_no_title no-title 1 1 1 RTS_OWNER_VIEW=1 RTS_MAP_WRITES=1)
    set(typed_mapper_env RTS_OWNER_VIEW=1 RTS_MAPPER_STREAM=1 RTS_BILLBOARD_LANE=1)
    add_mesh_lease_case(_typed_state typed-state 1 1 1 ${typed_mapper_env} RTS_TYPED_STATE=1)
    add_mesh_lease_case(_map_writes_typed typed-state 1 1 1 ${typed_mapper_env} RTS_TYPED_STATE=1 RTS_MAP_WRITES=1)
    add_mesh_lease_case(_typed_state_off typed-state-off 1 1 1 ${typed_mapper_env} RTS_TYPED_STATE=0)
    add_mesh_lease_case(_typed_state_invalid typed-state-off 1 1 1 ${typed_mapper_env} RTS_TYPED_STATE=10)
    add_mesh_lease_case(_writer_lane writer-lane 1 1 1 RTS_OWNER_VIEW=1 RTS_PACKET_LANE=1 RTS_MESH_PACKETS=1 RTS_QUEUE_FAST_STATE=1)
    add_mesh_lease_case(_writer_invalid both 1 1 10 RTS_OWNER_VIEW=1)
    add_mesh_lease_case(_writer_no_view writer-no-view 1 1 1 RTS_OWNER_VIEW=0)

    set(sprite_stream_env "RTS_ZH_OPTIMIZATIONS=1;RTS_SORTED_PACK=1;RTS_PARTICLE_ADMISSION=1")
    add_test(NAME core_native_w3d2_sprite_stream COMMAND core_native_w3d2_tests --sprite-stream-on)
    add_test(NAME core_native_w3d2_sprite_stream_off COMMAND core_native_w3d2_tests --sprite-stream-off)
    add_test(NAME core_native_w3d2_sprite_stream_invalid COMMAND core_native_w3d2_tests --sprite-stream-off)
    add_test(NAME core_native_w3d2_sprite_stream_no_view COMMAND core_native_w3d2_tests --sprite-stream-off)
    add_test(NAME core_native_w3d2_sprite_stream_no_title COMMAND core_native_w3d2_tests --sprite-stream-no-title)
    add_test(NAME core_native_w3d2_sprite_stream_no_admission COMMAND core_native_w3d2_tests --sprite-stream-no-admission)
    set_tests_properties(core_native_w3d2_sprite_stream core_native_w3d2_sprite_stream_no_title PROPERTIES
        ENVIRONMENT "${sprite_stream_env};RTS_SPRITE_STREAM=1;RTS_OWNER_VIEW=1")
    set_tests_properties(core_native_w3d2_sprite_stream_off PROPERTIES
        ENVIRONMENT "${sprite_stream_env};RTS_SPRITE_STREAM=0;RTS_OWNER_VIEW=1")
    set_tests_properties(core_native_w3d2_sprite_stream_invalid PROPERTIES
        ENVIRONMENT "${sprite_stream_env};RTS_SPRITE_STREAM=10;RTS_OWNER_VIEW=1")
    set_tests_properties(core_native_w3d2_sprite_stream_no_view PROPERTIES
        ENVIRONMENT "${sprite_stream_env};RTS_SPRITE_STREAM=1;RTS_OWNER_VIEW=0")
    set_tests_properties(core_native_w3d2_sprite_stream_no_admission PROPERTIES
        ENVIRONMENT "RTS_ZH_OPTIMIZATIONS=1;RTS_SORTED_PACK=1;RTS_PARTICLE_ADMISSION=0;RTS_SPRITE_STREAM=1;RTS_OWNER_VIEW=1")
    set_tests_properties(core_native_w3d2_sprite_stream core_native_w3d2_sprite_stream_off
        core_native_w3d2_sprite_stream_invalid core_native_w3d2_sprite_stream_no_view
        core_native_w3d2_sprite_stream_no_title core_native_w3d2_sprite_stream_no_admission PROPERTIES
        TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;sorting")

    function(add_billboard_lane_case suffix mode lane view)
        set(test_name "core_native_w3d2_billboard_lane${suffix}")
        add_test(NAME "${test_name}" COMMAND core_native_w3d2_tests "--billboard-lane${mode}")
        set(lane_env "${sprite_stream_env};RTS_SPRITE_STREAM=1;RTS_BILLBOARD_LANE=${lane};RTS_OWNER_VIEW=${view}")
        list(APPEND lane_env ${ARGN})
        set_tests_properties("${test_name}" PROPERTIES
            ENVIRONMENT "${lane_env}"
            TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;sorting")
    endfunction()
    add_billboard_lane_case("" "" 1 1)
    add_billboard_lane_case(_off -off 0 1)
    add_billboard_lane_case(_invalid -off 10 1)
    add_billboard_lane_case(_no_view -no-view 1 0)
    add_billboard_lane_case(_no_title -no-title 1 1)
    add_billboard_lane_case(_typed_state -typed-state 1 1 RTS_OWNER_STREAM=1 RTS_COMMAND_STREAM=1 RTS_TYPED_STATE=1)
    add_billboard_lane_case(_typed_state_off -typed-state-off 1 1 RTS_OWNER_STREAM=1 RTS_COMMAND_STREAM=1 RTS_TYPED_STATE=0)
    add_billboard_lane_case(_typed_state_no_title -typed-state-no-title 1 1 RTS_OWNER_STREAM=1 RTS_COMMAND_STREAM=1 RTS_TYPED_STATE=1)
    set(point_env RTS_OWNER_STREAM=1 RTS_COMMAND_STREAM=1)
    add_billboard_lane_case(_point_continue -point-continue 1 1 ${point_env} RTS_TYPED_STATE=0 RTS_POINT_CONTINUE=1)
    add_billboard_lane_case(_point_continue_typed -point-continue-typed 1 1 ${point_env} RTS_TYPED_STATE=1 RTS_POINT_CONTINUE=1)
    add_billboard_lane_case(_point_continue_off -point-continue-off 1 1 ${point_env} RTS_TYPED_STATE=0 RTS_POINT_CONTINUE=0)
    add_billboard_lane_case(_point_continue_invalid -point-continue-off 1 1 ${point_env} RTS_TYPED_STATE=0 RTS_POINT_CONTINUE=10)
    add_billboard_lane_case(_point_continue_no_title -point-continue-no-title 1 1 ${point_env} RTS_TYPED_STATE=1 RTS_POINT_CONTINUE=1)

    # Exercise the same pixels, barrier counts, nested lease, completion
    # service and stale ticket rejection with and without owner continuation.
    add_billboard_lane_case(_effect_batch -point-continue-typed 1 1 ${point_env} RTS_TYPED_STATE=1 RTS_POINT_CONTINUE=1 RTS_EFFECT_BATCH=1)
    add_billboard_lane_case(_effect_batch_off -point-continue-typed 1 1 ${point_env} RTS_TYPED_STATE=1 RTS_POINT_CONTINUE=1 RTS_EFFECT_BATCH=0)
    add_billboard_lane_case(_effect_batch_no_continue -point-continue-off 1 1 ${point_env} RTS_TYPED_STATE=0 RTS_POINT_CONTINUE=0 RTS_EFFECT_BATCH=1)
    add_billboard_lane_case(_effect_batch_invalid -point-continue-typed 1 1 ${point_env} RTS_TYPED_STATE=1 RTS_POINT_CONTINUE=1 RTS_EFFECT_BATCH=10)
    add_billboard_lane_case(_effect_batch_no_title -point-continue-no-title 1 1 ${point_env} RTS_TYPED_STATE=1 RTS_POINT_CONTINUE=1 RTS_EFFECT_BATCH=1)

    add_billboard_lane_case(_fusion -fusion 1 1 ${point_env} RTS_TYPED_STATE=0 RTS_EFFECT_BATCH=0 RTS_EFFECT_FUSION=1)
    add_billboard_lane_case(_fusion_typed -fusion-typed 1 1 ${point_env} RTS_TYPED_STATE=1 RTS_EFFECT_BATCH=1 RTS_EFFECT_FUSION=1)
    add_billboard_lane_case(_fusion_off -fusion-off 1 1 ${point_env} RTS_TYPED_STATE=0 RTS_EFFECT_FUSION=0)
    add_billboard_lane_case(_fusion_invalid -fusion-off 1 1 ${point_env} RTS_TYPED_STATE=0 RTS_EFFECT_FUSION=10)
    add_billboard_lane_case(_fusion_no_title -fusion-no-title 1 1 ${point_env} RTS_TYPED_STATE=1 RTS_EFFECT_FUSION=1)
    add_billboard_lane_case(_warm -warm 1 1 ${point_env} RTS_TYPED_STATE=0 RTS_EFFECT_FUSION=0 RTS_EFFECT_WARM=1)
    add_billboard_lane_case(_warm_typed -warm-typed 1 1 ${point_env} RTS_TYPED_STATE=1 RTS_EFFECT_FUSION=1 RTS_EFFECT_WARM=1)
    add_billboard_lane_case(_warm_off -warm-off 1 1 ${point_env} RTS_TYPED_STATE=0 RTS_EFFECT_WARM=0)
    add_billboard_lane_case(_warm_invalid -warm-off 1 1 ${point_env} RTS_TYPED_STATE=0 RTS_EFFECT_WARM=10)
    add_billboard_lane_case(_warm_no_title -warm-no-title 1 1 ${point_env} RTS_TYPED_STATE=1 RTS_EFFECT_WARM=1)

    set(deferred_sprite_env "RTS_SORTED_DEFER=1;RTS_SORTED_COMPACT=1;RTS_SORTED_COHORT=1;RTS_SORTED_RUNS=1")
    add_test(NAME core_native_w3d2_deferred_sprites COMMAND core_native_w3d2_tests --deferred-sprites)
    set_tests_properties(core_native_w3d2_deferred_sprites PROPERTIES
        ENVIRONMENT "${deferred_sprite_env}"
        TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;sorting")
    foreach(setting IN ITEMS 0 1 10)
        add_test(NAME core_native_w3d2_sorted_growth_${setting} COMMAND core_native_w3d2_tests --deferred-sprites)
        set_tests_properties(core_native_w3d2_sorted_growth_${setting} PROPERTIES
            ENVIRONMENT "${deferred_sprite_env};RTS_SORTED_GROWTH=${setting}"
            TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;sorting")
    endforeach()

    set(sort_pack_env "${deferred_sprite_env};RTS_ZH_OPTIMIZATIONS=1")
    add_test(NAME core_native_w3d2_sort_pack COMMAND core_native_w3d2_tests --sort-pack-on)
    add_test(NAME core_native_w3d2_sort_pack_off COMMAND core_native_w3d2_tests --sort-pack-off)
    add_test(NAME core_native_w3d2_sort_pack_invalid COMMAND core_native_w3d2_tests --sort-pack-off)
    add_test(NAME core_native_w3d2_sort_pack_no_title COMMAND core_native_w3d2_tests --sort-pack-no-title)
    add_test(NAME core_native_w3d2_sort_pack_direct COMMAND core_native_w3d2_tests --sort-pack-direct)
    add_test(NAME core_native_w3d2_sort_pack_both COMMAND core_native_w3d2_tests --sort-pack-both)
    set_tests_properties(core_native_w3d2_sort_pack PROPERTIES
        ENVIRONMENT "${sort_pack_env};RTS_SORT_PACK=1;RTS_SPRITE_PACK=0")
    set_tests_properties(core_native_w3d2_sort_pack_direct PROPERTIES
        ENVIRONMENT "${sort_pack_env};RTS_SORT_PACK=0;RTS_SPRITE_PACK=1")
    set_tests_properties(core_native_w3d2_sort_pack_both core_native_w3d2_sort_pack_no_title PROPERTIES
        ENVIRONMENT "${sort_pack_env};RTS_SORT_PACK=1;RTS_SPRITE_PACK=1")
    set_tests_properties(core_native_w3d2_sort_pack_off PROPERTIES ENVIRONMENT "${sort_pack_env};RTS_SORT_PACK=0;RTS_SPRITE_PACK=0")
    set_tests_properties(core_native_w3d2_sort_pack_invalid PROPERTIES ENVIRONMENT "${sort_pack_env};RTS_SORT_PACK=10;RTS_SPRITE_PACK=10")
    set_tests_properties(core_native_w3d2_sort_pack core_native_w3d2_sort_pack_off
        core_native_w3d2_sort_pack_direct core_native_w3d2_sort_pack_both
        core_native_w3d2_sort_pack_invalid core_native_w3d2_sort_pack_no_title PROPERTIES
        TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;sorting")

    add_test(NAME core_native_w3d2_sorted_cohort_off COMMAND core_native_w3d2_tests --sorted-cohort-off)
    add_test(NAME core_native_w3d2_sorted_cohort_on COMMAND core_native_w3d2_tests --sorted-cohort-on)
    set_tests_properties(core_native_w3d2_sorted_cohort_off PROPERTIES
        ENVIRONMENT "RTS_SORTED_RUNS=1;RTS_SORTED_COHORT=0")
    set_tests_properties(core_native_w3d2_sorted_cohort_on PROPERTIES
        ENVIRONMENT "RTS_SORTED_RUNS=1;RTS_SORTED_COHORT=1")
    set_tests_properties(core_native_w3d2_sorted_cohort_off core_native_w3d2_sorted_cohort_on PROPERTIES
        TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;sorting")

    # This fixture uses an unused light change to end a prefix. Mixed
    # lighting and replay are compared by core_game_rigid_draw_batch_tests.
    add_test(NAME core_native_w3d2_rigid_join_off COMMAND core_native_w3d2_tests --rigid-join-off)
    add_test(NAME core_native_w3d2_rigid_join_on COMMAND core_native_w3d2_tests --rigid-join-on)
    add_test(NAME core_native_w3d2_mesh_lanes COMMAND core_native_w3d2_tests --rigid-join-on)
    set_tests_properties(core_native_w3d2_rigid_join_off PROPERTIES
        ENVIRONMENT "RTS_RIGID_ADMISSION=1;RTS_RIGID_JOIN=0;RTS_RIGID_LIGHTS=0;RTS_MESH_LANES=0")
    set_tests_properties(core_native_w3d2_rigid_join_on PROPERTIES
        ENVIRONMENT "RTS_RIGID_ADMISSION=1;RTS_RIGID_JOIN=1;RTS_RIGID_LIGHTS=0;RTS_MESH_LANES=0")
    set_tests_properties(core_native_w3d2_mesh_lanes PROPERTIES
        ENVIRONMENT "RTS_RIGID_ADMISSION=1;RTS_RIGID_JOIN=1;RTS_RIGID_LIGHTS=0;RTS_MESH_LANES=1")
    set_tests_properties(core_native_w3d2_rigid_join_off core_native_w3d2_rigid_join_on core_native_w3d2_mesh_lanes PROPERTIES
        TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;rigid")

    # The stream requires both Zero Hour defaults and a concrete owner view.
    set(world_stream_env "RTS_ZH_OPTIMIZATIONS=1;RTS_RIGID_ADMISSION=1;RTS_RIGID_JOIN=1;RTS_RIGID_LIGHTS=0;RTS_MESH_LANES=1")
    add_test(NAME core_native_w3d2_world_stream COMMAND core_native_w3d2_tests --world-stream-on)
    add_test(NAME core_native_w3d2_world_stream_off COMMAND core_native_w3d2_tests --world-stream-off)
    add_test(NAME core_native_w3d2_world_stream_no_view COMMAND core_native_w3d2_tests --world-stream-off)
    add_test(NAME core_native_w3d2_world_stream_no_title COMMAND core_native_w3d2_tests --rigid-join-on)
    set_tests_properties(core_native_w3d2_world_stream PROPERTIES
        ENVIRONMENT "${world_stream_env};RTS_WORLD_STREAM=1;RTS_OWNER_VIEW=1")
    set_tests_properties(core_native_w3d2_world_stream_off PROPERTIES
        ENVIRONMENT "${world_stream_env};RTS_WORLD_STREAM=0;RTS_OWNER_VIEW=1")
    set_tests_properties(core_native_w3d2_world_stream_no_view PROPERTIES
        ENVIRONMENT "${world_stream_env};RTS_WORLD_STREAM=1;RTS_OWNER_VIEW=0")
    set_tests_properties(core_native_w3d2_world_stream_no_title PROPERTIES
        ENVIRONMENT "${world_stream_env};RTS_WORLD_STREAM=1;RTS_OWNER_VIEW=1")
    set_tests_properties(core_native_w3d2_world_stream core_native_w3d2_world_stream_off
        core_native_w3d2_world_stream_no_view core_native_w3d2_world_stream_no_title PROPERTIES
        TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;rigid")

    # Real threaded ranges, including the first (allocating) lit promotion.
    set(rigid_pack_env "RTS_ZH_OPTIMIZATIONS=1;RTS_RIGID_ADMISSION=1;RTS_RIGID_JOIN=1;RTS_RIGID_RANGES=1;RTS_RIGID_LIGHTS=1;RTS_MESH_LANES=0;RTS_WORLD_STREAM=0")
    add_test(NAME core_native_w3d2_rigid_pack COMMAND core_native_w3d2_tests --rigid-pack-on)
    add_test(NAME core_native_w3d2_rigid_pack_invalid COMMAND core_native_w3d2_tests --rigid-pack-off)
    add_test(NAME core_native_w3d2_rigid_pack_no_view COMMAND core_native_w3d2_tests --rigid-pack-off)
    add_test(NAME core_native_w3d2_rigid_pack_no_title COMMAND core_native_w3d2_tests --rigid-pack-no-title)
    set_tests_properties(core_native_w3d2_rigid_pack PROPERTIES
        ENVIRONMENT "${rigid_pack_env};RTS_RIGID_PACK=1;RTS_OWNER_VIEW=1")
    set_tests_properties(core_native_w3d2_rigid_pack_invalid PROPERTIES
        ENVIRONMENT "${rigid_pack_env};RTS_RIGID_PACK=10;RTS_OWNER_VIEW=1")
    set_tests_properties(core_native_w3d2_rigid_pack_no_view PROPERTIES
        ENVIRONMENT "${rigid_pack_env};RTS_RIGID_PACK=1;RTS_OWNER_VIEW=0")
    set_tests_properties(core_native_w3d2_rigid_pack_no_title PROPERTIES
        ENVIRONMENT "${rigid_pack_env};RTS_RIGID_PACK=1;RTS_OWNER_VIEW=1")
    set_tests_properties(core_native_w3d2_rigid_pack core_native_w3d2_rigid_pack_invalid
        core_native_w3d2_rigid_pack_no_view core_native_w3d2_rigid_pack_no_title PROPERTIES
        TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;rigid")

    set(draw_stream_env "RTS_ZH_OPTIMIZATIONS=1;RTS_RIGID_ADMISSION=1;RTS_RIGID_JOIN=1;RTS_RIGID_RANGES=1;RTS_RIGID_LIGHTS=1;RTS_MESH_LANES=0;RTS_RIGID_PACK=1;RTS_OWNER_VIEW=1")
    add_test(NAME core_native_w3d2_draw_stream COMMAND core_native_w3d2_tests --draw-stream-on)
    add_test(NAME core_native_w3d2_draw_stream_world COMMAND core_native_w3d2_tests --draw-stream-on)
    add_test(NAME core_native_w3d2_draw_stream_invalid COMMAND core_native_w3d2_tests --draw-stream-off)
    set_tests_properties(core_native_w3d2_draw_stream PROPERTIES
        ENVIRONMENT "${draw_stream_env};RTS_DRAW_STREAM=1;RTS_WORLD_STREAM=0")
    set_tests_properties(core_native_w3d2_draw_stream_world PROPERTIES
        ENVIRONMENT "${draw_stream_env};RTS_DRAW_STREAM=1;RTS_WORLD_STREAM=1")
    set_tests_properties(core_native_w3d2_draw_stream_invalid PROPERTIES
        ENVIRONMENT "${draw_stream_env};RTS_DRAW_STREAM=10;RTS_WORLD_STREAM=1")
    set_tests_properties(core_native_w3d2_draw_stream core_native_w3d2_draw_stream_world
        core_native_w3d2_draw_stream_invalid PROPERTIES
        TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;rigid")

    foreach(setting IN ITEMS 0 1 10)
        set(page_test "core_native_w3d2_rigid_page_${setting}")
        add_test(NAME ${page_test} COMMAND core_native_w3d2_tests --rigid-page)
        set_tests_properties(${page_test} PROPERTIES
            ENVIRONMENT "${draw_stream_env};RTS_DRAW_STREAM=1;RTS_WORLD_STREAM=1;RTS_MESH_TASK_PAGE=1;RTS_RIGID_PAGE=${setting}"
            TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;rigid")
    endforeach()

    function(add_light_chain_case suffix setting page)
        set(chain_test "core_native_w3d2_light_chain_${suffix}")
        add_test(NAME ${chain_test} COMMAND core_native_w3d2_tests --rigid-page)
        set_tests_properties(${chain_test} PROPERTIES
            ENVIRONMENT "${draw_stream_env};RTS_DRAW_STREAM=1;RTS_WORLD_STREAM=1;RTS_MESH_TASK_PAGE=1;RTS_RIGID_PAGE=${page};RTS_LIGHT_CHAIN=${setting}"
            TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;rigid")
    endfunction()
    add_light_chain_case(0 0 0)
    add_light_chain_case(1 1 0)
    add_light_chain_case(10 10 0)
    add_light_chain_case(page 1 1)

    foreach(chain IN ITEMS 0 1)
        set(writer_test "core_native_w3d2_rigid_run_writer_chain_${chain}")
        add_test(NAME ${writer_test} COMMAND core_native_w3d2_tests --rigid-run-writer)
        set_tests_properties(${writer_test} PROPERTIES
            ENVIRONMENT "${draw_stream_env};RTS_DRAW_STREAM=1;RTS_WORLD_STREAM=1;RTS_MESH_TASK_PAGE=1;RTS_RIGID_PAGE=0;RTS_RIGID_RUN_WRITER=1;RTS_LIGHT_CHAIN=${chain}"
            TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;rigid")
    endforeach()

    # Exercise the title startup path without per-feature switches, even
    # when launched from a benchmark shell with explicit overrides.
    function(add_renderer_defaults_case suffix mode)
        set(name "core_native_w3d2_defaults_${suffix}")
        set(clear_options)
        foreach(option IN ITEMS ZH_OPTIMIZATIONS VOLUME_PLAN SORTED_DEFER SPRITE_PACK PACKET_LANE
                SORT_PACK SORT_INTERNS BILLBOARD_LANE RIGID_PACK DRAW_STREAM WORLD_STREAM
                BILLBOARD_RUN EFFECT_BATCH
                MESH_STATE_STREAM MESH_WRITER OWNER_STREAM SPRITE_STREAM
                COMMAND_STREAM OWNER_VIEW QUEUE_FAST_STATE MESH_PACKETS PARTICLE_ADMISSION
                SORTED_PACK SORTED_COMPACT SORTED_COHORT SORTED_RUNS
                RIGID_ADMISSION RIGID_JOIN RIGID_RANGES RIGID_LIGHTS MESH_LANES)
            list(APPEND clear_options "RTS_${option}=unset:")
        endforeach()
        add_test(NAME ${name} COMMAND core_native_w3d2_tests "--${mode}")
        set_tests_properties(${name} PROPERTIES
            ENVIRONMENT_MODIFICATION "${clear_options}"
            TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS "renderer;native;defaults")
    endfunction()
    add_renderer_defaults_case(mesh mesh-lease-writer-lane)
    add_renderer_defaults_case(sorting sort-pack-both)
    add_renderer_defaults_case(billboard billboard-lane)
    add_renderer_defaults_case(rigid rigid-defaults)

    add_test(NAME core_native_w3d2_immutable_shadow_parallel
        COMMAND core_native_w3d2_tests --immutable-shadow-volume-parallel)
    set_tests_properties(core_native_w3d2_immutable_shadow_parallel PROPERTIES
        ENVIRONMENT "RTS_SHADOW_IMMUTABLE_RUNS=1"
        TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE
        LABELS "renderer;native;shadow"
    )
endif()

add_test(NAME core_native_w3d2_pinned_completion_poll
    COMMAND core_native_w3d2_tests --pinned-completion-poll)
set_tests_properties(core_native_w3d2_pinned_completion_poll PROPERTIES
    TIMEOUT 30 SKIP_RETURN_CODE 77 LABELS "renderer;native;completion;recovery")

add_test(NAME core_native_w3d2_open_recovery_serial
    COMMAND core_native_w3d2_tests --explicit-open-recovery-serial)
add_test(NAME core_native_w3d2_open_recovery_parallel
    COMMAND core_native_w3d2_tests --explicit-open-recovery-parallel)
set_tests_properties(
    core_native_w3d2_open_recovery_serial
    core_native_w3d2_open_recovery_parallel
    PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77 LABELS "renderer;native;recovery"
)

add_test(NAME core_native_w3d2_copy_preflight_serial
    COMMAND core_native_w3d2_tests --copy-active-preflight-serial)
add_test(NAME core_native_w3d2_copy_preflight_parallel
    COMMAND core_native_w3d2_tests --copy-active-preflight-parallel)
set_tests_properties(
    core_native_w3d2_copy_preflight_serial
    core_native_w3d2_copy_preflight_parallel
    PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77 LABELS "renderer;native;copy"
)
