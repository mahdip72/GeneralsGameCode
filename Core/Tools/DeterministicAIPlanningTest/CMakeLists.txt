set(_ai_owner_source
    "${CMAKE_SOURCE_DIR}/GeneralsMD/Code/GameEngine/Source/GameLogic/AI/AISkirmishPlayer.cpp")
set(_ai_owner_prefix_include
    "${CMAKE_CURRENT_BINARY_DIR}/AIOwnerProductionPrefix.inc")
if(NOT EXISTS "${_ai_owner_source}")
    message(FATAL_ERROR
        "Zero Hour owner source is required for the source-connected AI planning regression: ${_ai_owner_source}")
endif()
file(READ "${_ai_owner_source}" _ai_owner_source_text)
string(FIND "${_ai_owner_source_text}"
    "Bool AISkirmishPlayer::selectTeamToBuildCounterSerialFallback("
    _ai_owner_function_begin)
if(_ai_owner_function_begin LESS 0)
    message(FATAL_ERROR
        "Could not find the Zero Hour owner-planning function in ${_ai_owner_source}")
endif()
string(SUBSTRING "${_ai_owner_source_text}" ${_ai_owner_function_begin} -1
    _ai_owner_function_suffix)
string(FIND "${_ai_owner_function_suffix}"
    "rts::RecordAIPlanningOwnerCapture((UnsignedInt)candidateFacts.size());"
    _ai_owner_prefix_relative_begin)
if(_ai_owner_prefix_relative_begin LESS 0)
    message(FATAL_ERROR
        "Could not find the Zero Hour owner-planning prefix start in ${_ai_owner_source}")
endif()
math(EXPR _ai_owner_prefix_begin
    "${_ai_owner_function_begin} + ${_ai_owner_prefix_relative_begin}")
string(SUBSTRING "${_ai_owner_source_text}" ${_ai_owner_prefix_begin} -1
    _ai_owner_prefix_suffix)
string(FIND "${_ai_owner_prefix_suffix}"
    "TeamPrototype *selectedPrototype = NULL;" _ai_owner_prefix_end)
if(_ai_owner_prefix_end LESS 0)
    message(FATAL_ERROR
        "Could not find the Zero Hour owner-planning prefix continuation in ${_ai_owner_source}")
endif()
string(SUBSTRING "${_ai_owner_prefix_suffix}" 0 ${_ai_owner_prefix_end}
    _ai_owner_prefix)
string(FIND "${_ai_owner_prefix}" "!result.valid" _ai_owner_invalid_guard)
string(FIND "${_ai_owner_prefix}"
    "rts::RecordAIPlanningOwnerCommit(false);" _ai_owner_invalid_rejection)
if(_ai_owner_invalid_guard LESS 0 OR _ai_owner_invalid_rejection LESS 0)
    message(FATAL_ERROR
        "Zero Hour owner-planning prefix no longer preserves invalid-result rejection")
endif()
file(GENERATE OUTPUT "${_ai_owner_prefix_include}"
    CONTENT "${_ai_owner_prefix}\n")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${_ai_owner_source}")

add_executable(core_deterministic_ai_planning_tests
	DeterministicAIPlanningTest.cpp
    "${_ai_owner_prefix_include}")
target_include_directories(core_deterministic_ai_planning_tests PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(core_deterministic_ai_planning_tests PRIVATE core_task_runtime)
set_target_properties(core_deterministic_ai_planning_tests PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)
if(MINGW)
    target_link_options(core_deterministic_ai_planning_tests PRIVATE -mconsole)
endif()

add_test(NAME core_deterministic_ai_planning_tests
    COMMAND core_deterministic_ai_planning_tests --local-capacity)
set_tests_properties(core_deterministic_ai_planning_tests PROPERTIES TIMEOUT 30)

if(WIN32 AND MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT IS_VS6_BUILD
        AND (CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64" OR CMAKE_GENERATOR_PLATFORM STREQUAL "x64"
            OR (NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$")))
    # Compile the actual Zero Hour templates without dragging in the runtime
    # allocator, string library and Win32 globals through STLTypedefs.h.
    set(sparse_fixture "${CMAKE_CURRENT_BINARY_DIR}/SparseConditionOrder")
    file(GENERATE OUTPUT "${sparse_fixture}/Common/STLTypedefs.h" CONTENT "#pragma once\n")
    set(sparse_target core_sparse_condition_order_generalsmd_tests)
    add_executable(${sparse_target} SparseConditionOrderTest.cpp)
    target_include_directories(${sparse_target} PRIVATE
        "${sparse_fixture}" "${CMAKE_SOURCE_DIR}/GeneralsMD/Code/GameEngine/Include"
        "${CMAKE_SOURCE_DIR}/Core/Libraries/Include")
    target_compile_definitions(${sparse_target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    set_target_properties(${sparse_target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    foreach(mode IN ITEMS 0 1 11)
        add_test(NAME "${sparse_target}_${mode}" COMMAND ${sparse_target} "${mode}")
        set_tests_properties("${sparse_target}_${mode}" PROPERTIES TIMEOUT 30 ENVIRONMENT "RTS_LOGIC_ROWS=${mode}")
    endforeach()
endif()

if(WIN32)
    add_test(NAME core_ai_planning_publication_transaction_tests
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_CURRENT_SOURCE_DIR}/AIPlanningPublicationTransaction.Tests.ps1"
            -SourceRoot "${CMAKE_SOURCE_DIR}")
    set_tests_properties(core_ai_planning_publication_transaction_tests
        PROPERTIES TIMEOUT 30)
endif()
