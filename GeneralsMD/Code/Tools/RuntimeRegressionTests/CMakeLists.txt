add_library(z_xcrc OBJECT
    "${CMAKE_SOURCE_DIR}/Core/Tools/XferCrcSnapshotTest/XferCrcSnapshotTest.cpp"
)
target_include_directories(z_xcrc PRIVATE
    "${CMAKE_SOURCE_DIR}/Core/Tools/XferCrcSnapshotTest"
)
target_link_libraries(z_xcrc PRIVATE
    z_gameengine
    zi_always
)
set_target_properties(z_xcrc PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)

add_executable(z_runtime_regression_tests)

target_sources(z_runtime_regression_tests PRIVATE
    RuntimeRegressionTests.cpp
    Stage5AlliedCoordinationTests.cpp
    $<TARGET_OBJECTS:z_xcrc>
)

target_include_directories(z_runtime_regression_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/Core/Tools/XferCrcSnapshotTest"
)

# Exercise the same native runtime boundary as the title executable. On a
# historical non-product x86 graph this interface intentionally has no payload.
target_link_libraries(z_runtime_regression_tests PRIVATE
	comctl32
	core_debug
	core_profile_legacy
	imm32
	rts_product_runtime
	vfw32
	winmm
	z_gameengine
	z_gameenginedevice
	zi_always
)

add_test(NAME z_skirmish_ai_replay_epoch_tests COMMAND z_runtime_regression_tests --skirmish-ai-replay-epoch)
set_tests_properties(z_skirmish_ai_replay_epoch_tests PROPERTIES TIMEOUT 30)

add_test(NAME z_skirmish_ai_recovery_tests COMMAND z_runtime_regression_tests --skirmish-ai-recovery)
set_tests_properties(z_skirmish_ai_recovery_tests PROPERTIES TIMEOUT 30)

add_test(NAME z_skirmish_ai_strategy_tests COMMAND z_runtime_regression_tests --skirmish-ai-strategy)
set_tests_properties(z_skirmish_ai_strategy_tests PROPERTIES TIMEOUT 30)

add_test(NAME z_skirmish_ai_stage3_tests COMMAND z_runtime_regression_tests --skirmish-ai-stage3)
set_tests_properties(z_skirmish_ai_stage3_tests PROPERTIES TIMEOUT 30)

add_test(NAME z_skirmish_ai_stage4_tests COMMAND z_runtime_regression_tests --skirmish-ai-stage4)
set_tests_properties(z_skirmish_ai_stage4_tests PROPERTIES TIMEOUT 30)

add_test(NAME z_skirmish_ai_stage5_tests COMMAND z_runtime_regression_tests --skirmish-ai-stage5)
set_tests_properties(z_skirmish_ai_stage5_tests PROPERTIES TIMEOUT 30)

add_test(NAME z_skirmish_ai_runner_contract_tests COMMAND z_runtime_regression_tests --skirmish-ai-runner-contract)
set_tests_properties(z_skirmish_ai_runner_contract_tests PROPERTIES TIMEOUT 30)

add_test(NAME z_xfer_crc_snapshot_tests
    COMMAND z_runtime_regression_tests --xfer-crc-snapshot)
set_tests_properties(z_xfer_crc_snapshot_tests PROPERTIES TIMEOUT 30)

add_test(NAME z_skirmish_ai_legacy_save_selection_tests COMMAND z_runtime_regression_tests --skirmish-ai-legacy-save-selection)
set_tests_properties(z_skirmish_ai_legacy_save_selection_tests PROPERTIES TIMEOUT 30)

if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND WIN32 AND NOT IS_VS6_BUILD)
	foreach(_mode IN ITEMS native tool disabled override off invalid)
		add_test(NAME z_client_logic_defaults_${_mode}
			COMMAND z_runtime_regression_tests --client-logic-defaults ${_mode})
		set_tests_properties(z_client_logic_defaults_${_mode} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
	endforeach()
	foreach(_setting IN ITEMS 0 1 10)
		add_test(NAME z_client_lane_${_setting} COMMAND z_runtime_regression_tests --client-lane)
		set_tests_properties(z_client_lane_${_setting} PROPERTIES
			ENVIRONMENT "RTS_CLIENT_LANE=${_setting}" TIMEOUT 30)
	endforeach()
	add_test(NAME z_resolution_archive_policy_tests
		COMMAND z_runtime_regression_tests --resolution-archive-policy)
	set_tests_properties(z_resolution_archive_policy_tests PROPERTIES TIMEOUT 30)
	add_test(NAME z_light_prefix_tests COMMAND z_runtime_regression_tests --light-prefix)
	set_tests_properties(z_light_prefix_tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
	add_executable(z_point_group_startup_tests
		"${CMAKE_SOURCE_DIR}/Generals/Code/Tools/RuntimeRegressionTests/PointGroupStartupTest.cpp"
	)
	target_include_directories(z_point_group_startup_tests PRIVATE
		"${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas/WW3D2"
	)
	target_link_libraries(z_point_group_startup_tests PRIVATE
		comctl32
		core_debug
		core_profile_legacy
		core_ww3d2_native
		imm32
		rts_product_runtime
		vfw32
		winmm
		z_gameengine
		z_gameenginedevice
		zi_always
	)
	add_test(NAME z_point_group_startup_tests
		COMMAND z_point_group_startup_tests)
	set_tests_properties(z_point_group_startup_tests PROPERTIES TIMEOUT 30)
	include("${CMAKE_SOURCE_DIR}/Core/Tools/Stage5PerformanceFixtureTest/HeadlessMetricStartupTitleTest.cmake")
	rts_add_headless_metric_startup_test(z_runtime_regression_tests
		GeneralsMD z_headless_metric_startup_tests)
	include("${CMAKE_SOURCE_DIR}/Core/Tools/Stage5PerformanceFixtureTest/PerformanceReceiptOwnerBridgeTitleTest.cmake")
	rts_add_performance_receipt_owner_bridge_test(z_runtime_regression_tests
		GeneralsMD z_performance_receipt_owner_bridge_tests)
	include("${CMAKE_SOURCE_DIR}/Core/Tools/Stage5PerformanceFixtureTest/PerformanceReceiptProducerTitleTest.cmake")
	rts_add_performance_receipt_producer_test(z_runtime_regression_tests
		GeneralsMD z_performance_receipt_producer_tests)
	rts_add_performance_receipt_fresh_producer_test(z_runtime_regression_tests
		GeneralsMD z_performance_receipt_fresh_producer_tests)
	rts_add_performance_receipt_attempt_test(z_runtime_regression_tests
		GeneralsMD z_performance_receipt_attempt_tests)
	rts_add_performance_receipt_bootstrap_test(z_runtime_regression_tests
		GeneralsMD z_performance_receipt_bootstrap_tests)
	rts_add_performance_receipt_policy_test(z_runtime_regression_tests
		z_performance_receipt_policy_tests)
	rts_add_performance_receipt_mode_test(z_runtime_regression_tests
		z_performance_receipt_mode_tests)
	rts_add_performance_receipt_wide_path_test(z_runtime_regression_tests
		z_performance_receipt_wide_path_tests)
	include("${CMAKE_SOURCE_DIR}/Core/Tools/Stage5PerformanceFixtureTest/NativeReceiptTraceFileTest.cmake")
	rts_add_native_receipt_trace_file_test(z_runtime_regression_tests)
	add_test(NAME z_performance_receipt_consume_wide_path_tests
		COMMAND z_runtime_regression_tests --performance-receipt-consume-wide-path)
	set_tests_properties(z_performance_receipt_consume_wide_path_tests PROPERTIES
		TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/performance-receipt-wide-path")
	add_test(NAME z_performance_receipt_replay_caller_fence_tests
		COMMAND z_runtime_regression_tests --performance-receipt-replay-caller-fence)
	set_tests_properties(z_performance_receipt_replay_caller_fence_tests PROPERTIES
		TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/performance-receipt-producer")
	add_test(NAME z_performance_receipt_fresh_caller_fence_tests
		COMMAND z_runtime_regression_tests --performance-receipt-fresh-caller-fence)
	set_tests_properties(z_performance_receipt_fresh_caller_fence_tests PROPERTIES
		TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/performance-receipt-fresh-producer")
	add_test(NAME z_performance_receipt_replay_owner_shape_tests
		COMMAND z_runtime_regression_tests --performance-receipt-replay-owner-shape)
	set_tests_properties(z_performance_receipt_replay_owner_shape_tests PROPERTIES
		TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/performance-receipt-producer")
	add_test(NAME z_performance_receipt_practical_owner_shape_tests
		COMMAND z_runtime_regression_tests --performance-receipt-practical-owner-shape)
	set_tests_properties(z_performance_receipt_practical_owner_shape_tests PROPERTIES
		TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/performance-receipt-fresh-producer")
	add_executable(z_native_render_target_texture_tests
		"${CMAKE_SOURCE_DIR}/Core/Tools/NativeW3DTextureOwnerTest/NativeRenderTargetTextureTest.cpp"
	)
	target_include_directories(z_native_render_target_texture_tests PRIVATE
		"${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas/WW3D2"
		"${CMAKE_SOURCE_DIR}/GeneralsMD/Code/Libraries/Source/WWVegas"
	)
	target_link_libraries(z_native_render_target_texture_tests PRIVATE
		core_wwstub
		core_ww3d2_native
		z_ww3d2
		vfw32
		winmm
	)
	set_target_properties(z_native_render_target_texture_tests PROPERTIES
		CXX_STANDARD 20
		CXX_STANDARD_REQUIRED YES
		CXX_EXTENSIONS NO
	)
	add_test(NAME z_native_render_target_texture_tests
		COMMAND z_native_render_target_texture_tests)
	set_tests_properties(z_native_render_target_texture_tests PROPERTIES TIMEOUT 30)

	add_executable(z_native_line3d_render_tests
		"${CMAKE_SOURCE_DIR}/Core/Tools/NativeW3DLineTest/line3dprod.cpp"
	)
	target_include_directories(z_native_line3d_render_tests PRIVATE
		"${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas"
		"${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas/WW3D2"
		"${CMAKE_SOURCE_DIR}/GeneralsMD/Code/Libraries/Source/WWVegas"
		"${CMAKE_SOURCE_DIR}/GeneralsMD/Code/Libraries/Source/WWVegas/WW3D2"
	)
	target_link_libraries(z_native_line3d_render_tests PRIVATE
		core_wwstub
		core_ww3d2_native
		z_ww3d2
		vfw32
		winmm
	)
	set_target_properties(z_native_line3d_render_tests PROPERTIES
		CXX_STANDARD 20
		CXX_STANDARD_REQUIRED YES
		CXX_EXTENSIONS NO
	)
	add_test(NAME z_native_line3d_render_tests
		COMMAND z_native_line3d_render_tests)
	set_tests_properties(z_native_line3d_render_tests PROPERTIES TIMEOUT 60)

	# Exercise the real product AudioEventRTS/GameAudio implementations, not the
	# isolated manager fixture's runtime substitutes. The hook only sets capacity.
	target_link_libraries(z_runtime_regression_tests PRIVATE rts_native_audio_manager)
	target_compile_definitions(z_runtime_regression_tests PRIVATE RTS_NATIVE_AUDIO_TEST_HOOK)
	if(RTS_BUILD_OPTION_FFMPEG AND RTS_FFMPEG_RUNTIME_DLLS)
		# This executable now imports FFmpeg in every mode. Stage the exact
		# validated closure (including swresample/swscale), as the product install
		# already does, so direct build-tree invocations are app-local as well.
		add_custom_command(TARGET z_runtime_regression_tests POST_BUILD
			COMMAND "${CMAKE_COMMAND}" -E copy_if_different
				${RTS_FFMPEG_RUNTIME_DLLS} "$<TARGET_FILE_DIR:z_runtime_regression_tests>"
			COMMAND_EXPAND_LISTS
			VERBATIM
		)
	endif()
	add_test(NAME z_native_logical_audio_tests
		COMMAND z_runtime_regression_tests --native-logical-audio)
	set_tests_properties(z_native_logical_audio_tests PROPERTIES TIMEOUT 30)

	# Capture the target's full CMake link closure at configure time.  A direct
	# LINK_LIBRARIES property is insufficient because a legacy dependency can
	# arrive through an INTERFACE target several levels below the executable.
	# The audit also examines the generated linker command after the target is
	# built, so this file is a diagnostic input rather than the sole authority.
	set_property(GLOBAL PROPERTY RTS_RUNTIME_REGRESSION_CLOSURE_SEEN "")
	set_property(GLOBAL PROPERTY RTS_RUNTIME_REGRESSION_CLOSURE_LINES
		"target=z_runtime_regression_tests")

	function(rts_collect_runtime_regression_link_closure target_name)
		if(NOT TARGET "${target_name}")
			return()
		endif()

		get_property(seen_targets GLOBAL PROPERTY RTS_RUNTIME_REGRESSION_CLOSURE_SEEN)
		if("${target_name}" IN_LIST seen_targets)
			return()
		endif()
		set_property(GLOBAL APPEND PROPERTY RTS_RUNTIME_REGRESSION_CLOSURE_SEEN
			"${target_name}")

		get_property(closure_lines GLOBAL PROPERTY RTS_RUNTIME_REGRESSION_CLOSURE_LINES)
		list(APPEND closure_lines "dependency=${target_name}")
		set_property(GLOBAL PROPERTY RTS_RUNTIME_REGRESSION_CLOSURE_LINES
			"${closure_lines}")

		foreach(link_property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
			get_target_property(link_items "${target_name}" "${link_property}")
			if(NOT link_items OR link_items STREQUAL "link_items-NOTFOUND")
				continue()
			endif()

			foreach(link_item IN LISTS link_items)
				if("${link_item}" STREQUAL "")
					continue()
				endif()

				get_property(closure_lines GLOBAL PROPERTY RTS_RUNTIME_REGRESSION_CLOSURE_LINES)
				list(APPEND closure_lines "dependency=${link_item}")
				set_property(GLOBAL PROPERTY RTS_RUNTIME_REGRESSION_CLOSURE_LINES
					"${closure_lines}")

				# Follow the common CMake wrappers so transitive interface libraries
				# are represented.  Unresolved configuration expressions remain in
				# the diagnostic file and are checked by the generated linker command.
				set(candidate "${link_item}")
				if(candidate MATCHES "^\\$<LINK_ONLY:(.*)>$")
					set(candidate "${CMAKE_MATCH_1}")
				elseif(candidate MATCHES "^\\$<BUILD_INTERFACE:(.*)>$")
					set(candidate "${CMAKE_MATCH_1}")
				elseif(candidate MATCHES "^\\$<TARGET_NAME_IF_EXISTS:([^>]+)>$")
					set(candidate "${CMAKE_MATCH_1}")
				endif()

				if(TARGET "${candidate}")
					rts_collect_runtime_regression_link_closure("${candidate}")
				endif()
			endforeach()
		endforeach()
	endfunction()

	rts_collect_runtime_regression_link_closure(z_runtime_regression_tests)
	get_property(runtime_regression_closure GLOBAL PROPERTY
		RTS_RUNTIME_REGRESSION_CLOSURE_LINES)
	list(JOIN runtime_regression_closure "\n" runtime_regression_closure_text)
	file(WRITE "${CMAKE_BINARY_DIR}/z_runtime_regression_link_closure.txt"
		"${runtime_regression_closure_text}\n")

	add_test(NAME z_runtime_regression_graph_audit
		COMMAND powershell -NoProfile -ExecutionPolicy Bypass
			-File "${CMAKE_CURRENT_SOURCE_DIR}/RuntimeRegressionTestsGraphAudit.ps1"
			-SourceRoot "${CMAKE_SOURCE_DIR}"
			-BuildRoot "${CMAKE_BINARY_DIR}"
	)
	set_tests_properties(z_runtime_regression_graph_audit PROPERTIES TIMEOUT 240)

	add_test(NAME z_runtime_regression_graph_audit_self_test
		COMMAND powershell -NoProfile -ExecutionPolicy Bypass
			-File "${CMAKE_CURRENT_SOURCE_DIR}/RuntimeRegressionTestsGraphAudit.ps1"
			-SelfTest
	)
	set_tests_properties(z_runtime_regression_graph_audit_self_test PROPERTIES TIMEOUT 30)
endif()

add_test(NAME z_texture_load_queue_contract_tests COMMAND z_runtime_regression_tests --texture-load-queue-contract)
set_tests_properties(z_texture_load_queue_contract_tests PROPERTIES TIMEOUT 30)

if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND WIN32 AND NOT IS_VS6_BUILD
		AND RTS_BUILD_OPTION_FFMPEG AND FFMPEG_RUNTIME_DIR)
	# These tests share the same loader dependency set, not just the audio
	# mode. Keep the SDK lookup local to these test processes.
	set_tests_properties(
		z_skirmish_ai_replay_epoch_tests
		z_skirmish_ai_recovery_tests
		z_skirmish_ai_strategy_tests
		z_skirmish_ai_stage3_tests
		z_skirmish_ai_stage4_tests
		z_skirmish_ai_stage5_tests
		z_skirmish_ai_runner_contract_tests
		z_skirmish_ai_legacy_save_selection_tests
		z_native_logical_audio_tests
		z_texture_load_queue_contract_tests
		z_light_prefix_tests
		PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${FFMPEG_RUNTIME_DIR}"
	)
endif()
