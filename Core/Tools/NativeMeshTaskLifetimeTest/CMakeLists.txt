# CPU-only execution of the actual shared category traversal/task lifetime code.
set(generated_dir "${CMAKE_CURRENT_BINARY_DIR}/Generated")
set(mesh_source "${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas/WW3D2/nativew3dmeshrenderer.cpp")
set(generated_inputs "${generated_dir}/mesh-task-class.inc" "${generated_dir}/mesh-task-methods.inc"
    "${generated_dir}/mesh-task-visibility.inc")
add_custom_command(OUTPUT ${generated_inputs} "${generated_dir}/extraction-receipt.json"
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File "${CMAKE_CURRENT_SOURCE_DIR}/ExtractMethods.ps1"
        -SourceRoot "${CMAKE_SOURCE_DIR}" -OutputRoot "${generated_dir}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ExtractMethods.ps1" "${mesh_source}"
        "${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas/WW3D2/dx8renderer.h" VERBATIM)
add_custom_target(core_native_mesh_task_lifetime_extract DEPENDS ${generated_inputs} "${generated_dir}/extraction-receipt.json")
add_executable(core_native_mesh_task_lifetime_tests NativeMeshTaskLifetimeTest.cpp ${generated_inputs})
set_source_files_properties(${generated_inputs} PROPERTIES GENERATED TRUE HEADER_FILE_ONLY TRUE)
add_dependencies(core_native_mesh_task_lifetime_tests core_native_mesh_task_lifetime_extract)
target_include_directories(core_native_mesh_task_lifetime_tests PRIVATE "${generated_dir}"
    "${CMAKE_SOURCE_DIR}/Core/Libraries/Include")
set_target_properties(core_native_mesh_task_lifetime_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
add_test(NAME core_native_mesh_task_lifetime_tests COMMAND core_native_mesh_task_lifetime_tests)
set_tests_properties(core_native_mesh_task_lifetime_tests PROPERTIES TIMEOUT 30 LABELS "renderer;native;task-lifetime")
if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND WIN32)
    foreach(_mode IN ITEMS enabled linked default disabled invalid other optout no_visit)
        add_test(NAME core_native_tread_world_${_mode}
            COMMAND core_native_mesh_task_lifetime_tests --tread-world ${_mode})
        set_tests_properties(core_native_tread_world_${_mode} PROPERTIES
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
    endforeach()
    add_test(NAME core_native_mesh_profile COMMAND core_native_mesh_task_lifetime_tests --mesh-profile)
    set_tests_properties(core_native_mesh_profile PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
    foreach(_mode IN ITEMS native other default optout invalid disable no_page no_visit no_templates no_material no_stream)
        add_test(NAME core_native_rigid_walk_${_mode} COMMAND core_native_mesh_task_lifetime_tests --rigid-walk ${_mode})
        set_tests_properties(core_native_rigid_walk_${_mode} PROPERTIES
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
    endforeach()
    foreach(_setting IN ITEMS 1 0 10)
        add_test(NAME core_native_rigid_layout_${_setting} COMMAND core_native_mesh_task_lifetime_tests --rigid-walk native)
        set_tests_properties(core_native_rigid_layout_${_setting} PROPERTIES
            ENVIRONMENT "RTS_RIGID_LAYOUT=${_setting};RTS_CASTER_EPOCHS=1;RTS_RIGID_PACKET=0"
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
        add_test(NAME core_native_rigid_packet_${_setting} COMMAND core_native_mesh_task_lifetime_tests --rigid-walk native)
        set_tests_properties(core_native_rigid_packet_${_setting} PROPERTIES
            ENVIRONMENT "RTS_RIGID_PACKET=${_setting}"
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
    endforeach()
    foreach(_epochs IN ITEMS 1 0)
        add_test(NAME core_native_rigid_layout_packet_epochs_${_epochs}
            COMMAND core_native_mesh_task_lifetime_tests --rigid-walk native)
        set_tests_properties(core_native_rigid_layout_packet_epochs_${_epochs} PROPERTIES
            ENVIRONMENT "RTS_RIGID_LAYOUT=1;RTS_CASTER_EPOCHS=${_epochs};RTS_RIGID_PACKET=1"
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
    endforeach()
    foreach(_mode IN ITEMS native other optout invalid disable explicit)
        add_test(NAME core_native_mesh_defaults_${_mode} COMMAND core_native_mesh_task_lifetime_tests --mesh-defaults ${_mode})
        set_tests_properties(core_native_mesh_defaults_${_mode} PROPERTIES
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
    endforeach()
    foreach(_page IN ITEMS 0 1)
        add_test(NAME core_native_skin_container_${_page} COMMAND core_native_mesh_task_lifetime_tests --skin-container)
        set_tests_properties(core_native_skin_container_${_page} PROPERTIES
            ENVIRONMENT "RTS_MESH_TASK_PAGE=${_page};RTS_ZH_OPTIMIZATIONS=1;RTS_SKIN_SUBMIT=0"
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
    endforeach()
    add_test(NAME core_native_skin_submit_no_view COMMAND core_native_mesh_task_lifetime_tests --skin-submit)
    set_tests_properties(core_native_skin_submit_no_view PROPERTIES
        ENVIRONMENT "RTS_MESH_TASK_PAGE=1;RTS_ZH_OPTIMIZATIONS=1;RTS_SKIN_SUBMIT=1;RTS_OWNER_VIEW=0"
        SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
    foreach(_setting IN ITEMS 0 1 10)
        add_test(NAME core_native_category_plan_${_setting} COMMAND core_native_mesh_task_lifetime_tests --category-plan)
        set_tests_properties(core_native_category_plan_${_setting} PROPERTIES
            ENVIRONMENT "RTS_CATEGORY_PLAN=${_setting};RTS_CATEGORY_RANGES=0;RTS_MESH_TASK_PAGE=1;RTS_MATERIAL_STREAM=1;RTS_CATEGORY_STREAM=1;RTS_RIGID_LANES=1;RTS_MESH_TEMPLATES=1"
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
        foreach(_mode IN ITEMS task-page category-stream)
            if(_mode STREQUAL "task-page")
                set(_ranges_page 1)
            else()
                set(_ranges_page 0)
            endif()
            add_test(NAME core_native_category_ranges_${_ranges_page}_${_setting} COMMAND core_native_mesh_task_lifetime_tests --${_mode})
            set_tests_properties(core_native_category_ranges_${_ranges_page}_${_setting} PROPERTIES
                ENVIRONMENT "RTS_CATEGORY_RANGES=${_setting};RTS_MESH_TASK_PAGE=${_ranges_page};RTS_MATERIAL_STREAM=1;RTS_CATEGORY_STREAM=1;RTS_RIGID_STREAM=0;RTS_RIGID_LANES=1;RTS_MESH_TEMPLATES=1;RTS_MESH_VISIT=0;RTS_MESH_LANES=0;RTS_MESH_STREAM=0"
                SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
        endforeach()
        add_test(NAME core_native_skin_submit_${_setting} COMMAND core_native_mesh_task_lifetime_tests --skin-submit)
        set_tests_properties(core_native_skin_submit_${_setting} PROPERTIES
            ENVIRONMENT "RTS_MESH_TASK_PAGE=1;RTS_ZH_OPTIMIZATIONS=1;RTS_SKIN_SUBMIT=${_setting};RTS_MESH_VISIT=1;RTS_MESH_STREAM=1;RTS_MESH_TEMPLATES=1;RTS_WORLD_STREAM=1;RTS_OWNER_STREAM=1;RTS_OWNER_VIEW=1;RTS_MESH_WRITER=1;RTS_MESH_STATE_STREAM=1"
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
        add_test(NAME core_native_mesh_task_page_${_setting} COMMAND core_native_mesh_task_lifetime_tests --task-page)
        set_tests_properties(core_native_mesh_task_page_${_setting} PROPERTIES
            ENVIRONMENT "RTS_MESH_TASK_PAGE=${_setting};RTS_MATERIAL_STREAM=1;RTS_CATEGORY_STREAM=1;RTS_RIGID_STREAM=0;RTS_RIGID_LANES=1;RTS_MESH_TEMPLATES=1;RTS_MESH_VISIT=0;RTS_MESH_LANES=0;RTS_MESH_STREAM=0"
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
        add_test(NAME core_native_material_stream_${_setting} COMMAND core_native_mesh_task_lifetime_tests --category-stream)
        set_tests_properties(core_native_material_stream_${_setting} PROPERTIES
            ENVIRONMENT "RTS_MATERIAL_STREAM=${_setting};RTS_CATEGORY_STREAM=1;RTS_RIGID_STREAM=0;RTS_RIGID_LANES=1;RTS_MESH_TEMPLATES=1;RTS_MESH_VISIT=0"
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
        add_test(NAME core_native_category_stream_${_setting} COMMAND core_native_mesh_task_lifetime_tests --category-stream)
        set_tests_properties(core_native_category_stream_${_setting} PROPERTIES
            ENVIRONMENT "RTS_CATEGORY_STREAM=${_setting};RTS_MATERIAL_STREAM=0;RTS_RIGID_STREAM=0;RTS_RIGID_LANES=1;RTS_MESH_TEMPLATES=1;RTS_MESH_VISIT=0"
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
        add_test(NAME core_native_mesh_visit_${_setting} COMMAND core_native_mesh_task_lifetime_tests --mesh-visit)
        set_tests_properties(core_native_mesh_visit_${_setting} PROPERTIES
            ENVIRONMENT "RTS_MESH_VISIT=${_setting};RTS_MESH_STREAM=1;RTS_RIGID_LANES=1;RTS_MESH_LANES=1"
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
        set_property(TEST core_native_material_stream_${_setting} core_native_category_stream_${_setting}
            core_native_mesh_visit_${_setting} APPEND PROPERTY ENVIRONMENT "RTS_MESH_TASK_PAGE=0")
    endforeach()
    foreach(_page IN ITEMS 0 1)
        add_test(NAME core_native_category_ranges_writer_${_page} COMMAND core_native_mesh_task_lifetime_tests --task-page)
        set_tests_properties(core_native_category_ranges_writer_${_page} PROPERTIES
            ENVIRONMENT "RTS_CATEGORY_RANGES=1;RTS_MESH_TASK_PAGE=1;RTS_RIGID_RUN_WRITER=1;RTS_RIGID_PAGE=${_page};RTS_DRAW_STREAM=1;RTS_WORLD_STREAM=1;RTS_OWNER_VIEW=1;RTS_MATERIAL_STREAM=1;RTS_CATEGORY_STREAM=1;RTS_RIGID_STREAM=0;RTS_RIGID_LANES=1;RTS_MESH_TEMPLATES=1;RTS_MESH_VISIT=0;RTS_MESH_LANES=0;RTS_MESH_STREAM=0"
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
    endforeach()
    foreach(_view IN ITEMS 0 1)
        add_test(NAME core_native_mesh_task_page_rigid_${_view} COMMAND core_native_mesh_task_lifetime_tests --task-page)
        set_tests_properties(core_native_mesh_task_page_rigid_${_view} PROPERTIES
            ENVIRONMENT "RTS_RIGID_PAGE=1;RTS_RIGID_RUN_WRITER=0;RTS_MESH_TASK_PAGE=1;RTS_DRAW_STREAM=1;RTS_WORLD_STREAM=1;RTS_OWNER_VIEW=${_view};RTS_MATERIAL_STREAM=1;RTS_CATEGORY_STREAM=1;RTS_RIGID_STREAM=0;RTS_RIGID_LANES=1;RTS_MESH_TEMPLATES=1;RTS_MESH_VISIT=0;RTS_MESH_LANES=0;RTS_MESH_STREAM=0"
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
    endforeach()
    # Each setting gets a fresh process because the native switches are
    # intentionally read once. Both the default and the override cases run
    # the same queue, interruption and exactly-once assertions.
    function(add_rigid_run_writer_case name title flag page draw world view zh)
        add_test(NAME core_native_rigid_run_writer_${name}
            COMMAND core_native_mesh_task_lifetime_tests --rigid-run-writer ${title})
        set_tests_properties(core_native_rigid_run_writer_${name} PROPERTIES
            ENVIRONMENT "RTS_RIGID_RUN_WRITER=${flag};RTS_MESH_TASK_PAGE=${page};RTS_DRAW_STREAM=${draw};RTS_WORLD_STREAM=${world};RTS_OWNER_VIEW=${view};RTS_ZH_OPTIMIZATIONS=${zh};RTS_RIGID_PAGE=0;RTS_MATERIAL_STREAM=1;RTS_CATEGORY_STREAM=1;RTS_RIGID_STREAM=0;RTS_RIGID_LANES=1;RTS_MESH_TEMPLATES=1;RTS_MESH_VISIT=0;RTS_MESH_LANES=0;RTS_MESH_STREAM=0"
            SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
    endfunction()
    add_rigid_run_writer_case(unset unset "" 1 1 1 1 1)
    add_rigid_run_writer_case(disabled native 0 1 1 1 1 1)
    add_rigid_run_writer_case(enabled native 1 1 1 1 1 1)
    add_rigid_run_writer_case(invalid native 10 1 1 1 1 1)
    add_rigid_run_writer_case(linked native 1 0 1 1 1 1)
    add_rigid_run_writer_case(no_draw native 1 1 0 1 1 1)
    add_rigid_run_writer_case(no_world native 1 1 1 0 1 1)
    add_rigid_run_writer_case(no_view native 1 1 1 1 0 1)
    add_rigid_run_writer_case(other_title other 1 1 1 1 1 1)
    add_rigid_run_writer_case(optout optout 1 1 1 1 1 0)
    add_test(NAME core_native_mesh_task_page_only COMMAND core_native_mesh_task_lifetime_tests --task-page)
    set_tests_properties(core_native_mesh_task_page_only PROPERTIES
        ENVIRONMENT "RTS_MESH_TASK_PAGE=1;RTS_CATEGORY_STREAM=0;RTS_RIGID_STREAM=0;RTS_RIGID_LANES=0;RTS_MESH_TEMPLATES=0;RTS_MESH_VISIT=0;RTS_MESH_LANES=0;RTS_MESH_STREAM=0;RTS_MATERIAL_STREAM=0"
        SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "renderer;native;task-lifetime")
    set_tests_properties(core_native_mesh_task_lifetime_tests PROPERTIES ENVIRONMENT "RTS_RIGID_STREAM=0;RTS_MESH_TEMPLATES=0;RTS_MESH_LANES=0;RTS_MESH_STREAM=0;RTS_RIGID_LANES=0;RTS_VISIT_STREAM=0")
    add_test(NAME core_native_mesh_task_lifetime_tests_rigid_lanes COMMAND core_native_mesh_task_lifetime_tests)
    set_tests_properties(core_native_mesh_task_lifetime_tests_rigid_lanes PROPERTIES
        ENVIRONMENT "RTS_RIGID_STREAM=0;RTS_MESH_TEMPLATES=0;RTS_MESH_LANES=0;RTS_MESH_STREAM=0;RTS_RIGID_LANES=1"
        TIMEOUT 30 LABELS "renderer;native;task-lifetime")
    add_test(NAME core_native_mesh_task_lifetime_tests_stream COMMAND core_native_mesh_task_lifetime_tests --stream)
    add_test(NAME core_native_mesh_task_lifetime_tests_skin COMMAND core_native_mesh_task_lifetime_tests)
    add_test(NAME core_native_mesh_task_lifetime_tests_invalid COMMAND core_native_mesh_task_lifetime_tests)
    set_tests_properties(core_native_mesh_task_lifetime_tests_stream core_native_mesh_task_lifetime_tests_skin core_native_mesh_task_lifetime_tests_invalid
        PROPERTIES TIMEOUT 30 LABELS "renderer;native;task-lifetime")
    set_tests_properties(core_native_mesh_task_lifetime_tests_stream PROPERTIES ENVIRONMENT "RTS_RIGID_STREAM=1;RTS_MESH_TEMPLATES=1;RTS_MESH_LANES=1;RTS_MESH_STREAM=1;RTS_RIGID_LANES=0;RTS_VISIT_STREAM=1")
    set_tests_properties(core_native_mesh_task_lifetime_tests_skin PROPERTIES ENVIRONMENT "RTS_RIGID_STREAM=0;RTS_MESH_TEMPLATES=1;RTS_MESH_LANES=0;RTS_MESH_STREAM=1;RTS_RIGID_LANES=0")
    set_tests_properties(core_native_mesh_task_lifetime_tests_invalid PROPERTIES ENVIRONMENT "RTS_RIGID_STREAM=10;RTS_MESH_TEMPLATES=10;RTS_MESH_LANES=10;RTS_MESH_STREAM=10;RTS_RIGID_LANES=10;RTS_VISIT_STREAM=10")
endif()
