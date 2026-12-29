# Compile the selected production code from each title in isolation.
# CMake regeneration follows source changes, and missing anchors fail closed.
function(sleepy_section text begin end result)
    string(FIND "${text}" "${begin}" _start)
    if(_start LESS 0)
        message(FATAL_ERROR "Sleepy scheduler start anchor missing: ${begin}")
    endif()
    string(SUBSTRING "${text}" ${_start} -1 _tail)
    string(FIND "${_tail}" "${end}" _finish)
    if(_finish LESS 0)
        message(FATAL_ERROR "Sleepy scheduler end anchor missing: ${end}")
    endif()
    string(LENGTH "${begin}" _begin_length)
    string(SUBSTRING "${_tail}" ${_begin_length} -1 _after)
    string(FIND "${_after}" "${begin}" _duplicate)
    if(NOT _duplicate EQUAL -1)
        message(FATAL_ERROR "Sleepy scheduler start anchor is not unique: ${begin}")
    endif()
    string(SUBSTRING "${_tail}" 0 ${_finish} _section)
    set(${result} "${_section}" PARENT_SCOPE)
endfunction()

foreach(_title IN ITEMS Generals GeneralsMD)
    set(_source "${CMAKE_SOURCE_DIR}/${_title}/Code/GameEngine/Source/GameLogic/System/GameLogic.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_source}")
    file(READ "${_source}" _text)
    sleepy_section("${_text}" "void GameLogic::eraseSleepyUpdate(Int i)"
        "void GameLogic::pushSleepyUpdate(" _methods)
    sleepy_section("${_text}" "const Int MAX_SUO = 256;"
        "currentObject->removeFromList(" _destroy)
    string(FIND "${_methods}" "#if defined(_WIN64) && defined(DIRECT_UPDATEMODULE_ACCESS)" _sift_guard)
    string(FIND "${_destroy}" "#if defined(_WIN64) && defined(DIRECT_UPDATEMODULE_ACCESS) && !defined(ALLOW_NONSLEEPY_UPDATES)" _destroy_guard)
    if(_sift_guard LESS 0 OR _destroy_guard LESS 0)
        message(FATAL_ERROR "${_title} no longer contains the expected native sleepy paths")
    endif()

    sleepy_section("${_text}" "UnsignedInt candidateCount = 0;" "UnsignedInt outputCopies = 2;" _count)
    sleepy_section("${_text}" "UnsignedInt captured = 0;" "if (captured == 0)" _capture)
    set(_generated "${CMAKE_CURRENT_BINARY_DIR}/${_title}")
    file(GENERATE OUTPUT "${_generated}/PhysicsCandidates.inc"
        CONTENT "${_count}\n${_capture}\n")
    file(GENERATE OUTPUT "${_generated}/SleepyProduction.inc"
        CONTENT "${_methods}\nvoid GameLogic::collectAndErase(Object* currentObject)\n{\n${_destroy}\n}\n")
    string(TOLOWER "${_title}" _name)
    set(_target "core_sleepy_scheduler_${_name}_tests")
    add_executable(${_target} SleepySchedulerContractTest.cpp PhysicsCandidateTest.cpp
        "${_generated}/SleepyProduction.inc" "${_generated}/PhysicsCandidates.inc")
    target_include_directories(${_target} PRIVATE "${_generated}" "${CMAKE_SOURCE_DIR}/Core/GameEngine/Include")
    target_compile_definitions(${_target} PRIVATE DIRECT_UPDATEMODULE_ACCESS)
    set_target_properties(${_target} PROPERTIES CXX_STANDARD 17
        CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    add_test(NAME ${_target} COMMAND ${_target})
    set_tests_properties(${_target} PROPERTIES TIMEOUT 60)

    if(_title STREQUAL "GeneralsMD" AND MSVC AND (CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64"
            OR CMAKE_GENERATOR_PLATFORM STREQUAL "x64"
            OR (NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$")))
        target_compile_definitions(${_target} PRIVATE TEST_ZH_UPDATE_STREAM RTS_ZEROHOUR=1)
        set(_horde "${CMAKE_SOURCE_DIR}/Core/Libraries/Include/Lib/HordeObjectComputationIslandAdapter.inl")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_horde}")
        file(READ "${_horde}" _adapter)
        sleepy_section("${_adapter}" "UnsignedInt scheduledPriority(" "struct PreparedHordeState" heap)
        sleepy_section("${_adapter}" "Bool captureContiguousHordePrefix(" "Bool ensurePreparedStorage(" prefix)
        sleepy_section("${_adapter}" "Bool ConsumeHordeObjectComputationIsland(GameLogic *logic,"
            "const rts::SimulationMergedCommand *merged =" horde_guard)
        sleepy_section("${_text}" "Bool consumePhysicsIntegrationPrefix(GameLogic *logic,"
            "Object *rootOwner =" physics_guard)
        sleepy_section("${_text}" "UpdateSleepTime sleepLen = UPDATE_SLEEP_NONE;"
            "// else defer it till next frame and re-push it" dispatch)
        string(REPLACE "zh_update::stream()" "active" prefix "${prefix}")
        configure_file(UpdateStreamTest.cpp.in "${_generated}/UpdateStream.cpp" @ONLY)
        add_executable(core_update_stream_generalsmd_tests "${_generated}/UpdateStream.cpp")
        target_include_directories(core_update_stream_generalsmd_tests PRIVATE
            "${CMAKE_SOURCE_DIR}/Core/GameEngine/Include"
            "${CMAKE_SOURCE_DIR}/Core/Libraries/Include"
            "${CMAKE_SOURCE_DIR}/GeneralsMD/Code/GameEngine/Source/GameLogic/System")
        target_compile_definitions(core_update_stream_generalsmd_tests PRIVATE DIRECT_UPDATEMODULE_ACCESS)
        target_compile_features(core_update_stream_generalsmd_tests PRIVATE cxx_std_17)
        add_test(NAME core_update_stream_generalsmd_tests COMMAND core_update_stream_generalsmd_tests)
        set_tests_properties(core_update_stream_generalsmd_tests PROPERTIES TIMEOUT 30)
    endif()
endforeach()
