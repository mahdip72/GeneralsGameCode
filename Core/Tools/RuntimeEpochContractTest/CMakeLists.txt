add_executable(core_runtime_epoch_contract_tests
    RuntimeEpochContractTest.cpp
)

target_link_libraries(core_runtime_epoch_contract_tests PRIVATE
    core_runtime_epoch_contract
)

set_target_properties(core_runtime_epoch_contract_tests PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)

add_test(NAME core_runtime_epoch_contract_tests
    COMMAND core_runtime_epoch_contract_tests
)
set_tests_properties(core_runtime_epoch_contract_tests PROPERTIES TIMEOUT 30)

add_executable(core_replay_command_contract_tests
    ReplayCommandContractTest.cpp
)

target_include_directories(core_replay_command_contract_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/Core/Libraries/Include
)

target_link_libraries(core_replay_command_contract_tests PRIVATE
	core_replay_command_contract
)

set_target_properties(core_replay_command_contract_tests PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)

add_test(NAME core_replay_command_contract_tests
    COMMAND core_replay_command_contract_tests
)
set_tests_properties(core_replay_command_contract_tests PROPERTIES TIMEOUT 30)

if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    add_executable(core_native_replay_writer_tests NativeReplayWriterTest.cpp)
    target_compile_features(core_native_replay_writer_tests PRIVATE cxx_std_20)
    target_include_directories(core_native_replay_writer_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Core/Libraries/Include)
    target_link_libraries(core_native_replay_writer_tests PRIVATE
        core_runtime_epoch_contract core_replay_command_contract)
    add_test(NAME core_native_replay_writer_tests COMMAND core_native_replay_writer_tests)
    set_tests_properties(core_native_replay_writer_tests PROPERTIES TIMEOUT 30)
endif()
