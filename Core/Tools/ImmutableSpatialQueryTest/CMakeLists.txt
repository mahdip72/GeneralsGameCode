cmake_minimum_required(VERSION 3.20)
project(ImmutableSpatialQueryIsolatedTest LANGUAGES CXX)

enable_testing()

add_executable(immutable_spatial_query_tests
    ImmutableSpatialQueryTest.cpp
)
target_link_libraries(immutable_spatial_query_tests PRIVATE
    core_task_runtime
)
set_target_properties(immutable_spatial_query_tests PROPERTIES
    # The harness intentionally uses std::thread for real concurrent ranges;
    # it is not presented as a C++98 test executable.
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)

if(MSVC)
    target_compile_options(immutable_spatial_query_tests PRIVATE /W4)
else()
    target_compile_options(immutable_spatial_query_tests PRIVATE
        -Wall -Wextra -Wpedantic
    )
endif()

add_test(NAME immutable_spatial_query_tests
    COMMAND immutable_spatial_query_tests --local-capacity
)
set_tests_properties(immutable_spatial_query_tests PROPERTIES TIMEOUT 30)

# Exercise the actual no-capture state transitions and owner admission in
# isolation. Keep the runtime's stale checks and the real fallback counters.
if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT IS_VS6_BUILD)
    function(spatial_section source begin end result)
        string(FIND "${${source}}" "${begin}" first)
        if(first LESS 0)
            message(FATAL_ERROR "Missing spatial source anchor ${begin}")
        endif()
        string(SUBSTRING "${${source}}" ${first} -1 tail)
        string(FIND "${tail}" "${end}" last)
        if(last LESS 0)
            message(FATAL_ERROR "Missing spatial end anchor ${end}")
        endif()
        string(SUBSTRING "${tail}" 0 ${last} code)
        set(${result} "${code}" PARENT_SCOPE)
    endfunction()
    set(header "${CMAKE_SOURCE_DIR}/Core/GameEngine/Include/GameLogic/ImmutableSpatialQueryRuntime.h")
    set(engine "${CMAKE_SOURCE_DIR}/Core/GameEngine/Source/GameLogic/System/ImmutableSpatialQueryRuntime.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${header}" "${engine}")
    file(READ "${header}" types)
    file(READ "${engine}" runtime)
    string(REPLACE "\r\n" "\n" runtime "${runtime}")
    spatial_section(types "enum LiveImmutableSpatialConsumer" "// The persistent owner" api)
    spatial_section(runtime "Bool ShouldCaptureLiveImmutableSpatialArena(" "void CommitLive" should_capture)
    spatial_section(runtime "enum LiveImmutableSpatialCollectionState" "struct LiveImmutableSpatialPreparedOwner" states)
    spatial_section(runtime "void invalidateLifecycle()" "Bool capture(" invalidation)
    spatial_section(runtime "UnsignedInt collectionEpoch() const" "Bool queue(" publish)
    spatial_section(runtime "void clearCollection()" "static Bool sameFloat(" clear)
    spatial_section(runtime "static Int consumerIndex(" "const rts::ImmutableSpatialArenaHeader *arenaHeader()" consumers)
    spatial_section(runtime "rts::ImmutableSpatialJobSystemMetrics claimMetrics(" "static Bool addArrayBytes(" metrics)
    spatial_section(runtime "void recordUnexpected(" "private:" unexpected)
    spatial_section(runtime "LiveImmutableSpatialQueryResult query(" "const Object *object = owner->friend_getObject();" query_start)
    spatial_section(runtime "UnsignedInt GetLiveImmutableSpatialCollectionEpoch()" "Bool CaptureLiveImmutableSpatialArena(" epoch)
    spatial_section(runtime "LiveImmutableSpatialCollectionPreflightResult\nPreflightLiveImmutableSpatialQueryScheduler()" "Bool MeasureLive" preflight)
    spatial_section(runtime "void PublishLiveImmutableSpatialNoCaptureState(" "Bool IsLive" no_capture)
    if(MSVC AND (CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64"
            OR CMAKE_GENERATOR_PLATFORM STREQUAL "x64"
            OR (NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$")))
        # Compare the actual Zero Hour loop and cell edits against its ordinary
        # linked walk in the same fixture. No game or graphics runtime needed.
        set(zh_code "${CMAKE_SOURCE_DIR}/GeneralsMD/Code/GameEngine")
        set(pm "${zh_code}/Source/GameLogic/Object/PartitionManager.cpp")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${pm}")
        file(READ "${pm}" manager)
        string(REPLACE "\r\n" "\n" manager "${manager}")
        spatial_section(manager "static Bool distCalcProc_CenterAndCenter_2D(\n"
            "static Bool distCalcProc_CenterAndCenter_3D(\n" distances)
        spatial_section(manager "void PartitionCell::friend_addToCellList("
            "void PartitionCell::getCellCenterPos(" link_edits)
        spatial_section(manager "void CellAndObjectIntersection::addCoverage("
            "PartitionCell::PartitionCell()" coverage)
        spatial_section(manager "void PartitionData::removeAllTouchedCells("
            "void PartitionData::addSubPixToCoverage(" clear_coverage)
        spatial_section(manager "void PartitionData::doSmallFill("
            "void PartitionData::addPossibleCollisions(" small_fill)
        spatial_section(manager "Object *PartitionManager::getClosestObjects("
            "Object *PartitionManager::getClosestObject(" closest)
        # Select the pre-existing (non-x64) linked list implementation as an
        # independent reference, including its original indirect distance calls.
        string(REPLACE "#if defined(_WIN64) && defined(_M_X64)" "#if 0" control "${closest}")
        string(REPLACE "PartitionManager::getClosestObjects(" "PartitionManager::reference(" control "${control}")
        configure_file(SpatialRowsTest.cpp.in "GeneralsMD/SpatialRows.cpp" @ONLY)
        # Test the live Zero Hour feature-switch policy and native environment reads.
        add_executable(core_zh_logic_default_options_tests LogicDefaultOptionsTest.cpp)
        target_include_directories(core_zh_logic_default_options_tests PRIVATE "${zh_code}/Include")
        set_target_properties(core_zh_logic_default_options_tests PROPERTIES
            CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
        add_test(NAME core_zh_logic_default_options_tests COMMAND core_zh_logic_default_options_tests)
        set_tests_properties(core_zh_logic_default_options_tests PROPERTIES TIMEOUT 30)
        set(rows_target core_spatial_rows_generalsmd_tests)
        add_executable(${rows_target} "${CMAKE_CURRENT_BINARY_DIR}/GeneralsMD/SpatialRows.cpp")
        target_include_directories(${rows_target} PRIVATE "${zh_code}/Include")
        set_target_properties(${rows_target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
        add_test(NAME ${rows_target} COMMAND ${rows_target})
        set_tests_properties(${rows_target} PROPERTIES TIMEOUT 30)
    endif()
    foreach(title IN ITEMS Generals GeneralsMD)
        set(owner "${CMAKE_SOURCE_DIR}/${title}/Code/GameEngine/Source/GameLogic/System/GameLogic.cpp")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${owner}")
        file(READ "${owner}" game)
        string(REPLACE "\r\n" "\n" game "${game}")
        spatial_section(game "Bool immutableSpatialArenaCaptured = FALSE;" "#endif" locals)
        spatial_section(game "if (immutableSpatialArenaCaptured && immutableSpatialPolicyEpoch" "#endif" check)
        spatial_section(game "#if defined(_WIN64)\n\t\t\tif (immutableSpatialArenaCaptured &&\n" "#endif" admission)
        spatial_section(game "if (immutableSpatialArenaCaptured)\n" "#endif" finish)
        string(TOLOWER "${title}" name)
        set(target "core_spatial_prefix_${name}_tests")
        configure_file(SpatialPrefixTest.cpp.in "${title}/Prefix.cpp" @ONLY)
        add_executable(${target} "${CMAKE_CURRENT_BINARY_DIR}/${title}/Prefix.cpp")
        target_link_libraries(${target} PRIVATE core_task_runtime)
        set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
        add_test(NAME ${target} COMMAND ${target})
        set_tests_properties(${target} PROPERTIES TIMEOUT 30)
    endforeach()
endif()
