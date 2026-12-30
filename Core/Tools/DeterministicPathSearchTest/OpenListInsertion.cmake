# Exercise live fixed-mode intrusive open-list methods without constructing a game.
# Standalone extraction: cmake -DOPEN_LIST_SOURCE_ROOT=... -DOPEN_LIST_BINARY_DIR=... -P ...
file(READ "${OPEN_LIST_SOURCE_ROOT}/Core/GameEngine/Source/GameLogic/AI/AIPathfind.cpp" _open_source)
file(READ "${OPEN_LIST_SOURCE_ROOT}/Core/GameEngine/Include/GameLogic/AIPathfind.h" _open_header)
string(REPLACE "\r\n" "\n" _open_source "${_open_source}")
string(REPLACE "\r\n" "\n" _open_header "${_open_header}")
file(MAKE_DIRECTORY "${OPEN_LIST_BINARY_DIR}")
configure_file("${OPEN_LIST_SOURCE_ROOT}/Core/Libraries/Include/Lib/BoundedFreeCounter.h"
    "${OPEN_LIST_BINARY_DIR}/BoundedFreeCounter.h" COPYONLY)
# Exercise the real list owner and both its constructor and reset method.
string(FIND "${_open_header}" "class PathfindCellList\n{" _list_start)
if(_list_start LESS 0)
    message(FATAL_ERROR "Missing PathfindCellList definition")
endif()
string(SUBSTRING "${_open_header}" ${_list_start} -1 _list_suffix)
string(FIND "${_list_suffix}" "\n};" _list_end)
if(_list_end LESS 0)
    message(FATAL_ERROR "Missing PathfindCellList boundary")
endif()
math(EXPR _list_length "${_list_end} + 3")
string(SUBSTRING "${_list_suffix}" 0 ${_list_length} _list)
string(REPLACE "private:" "public:" _list "${_list}")
file(WRITE "${OPEN_LIST_BINARY_DIR}/OpenListCellList.inc" "${_list}\n")
set(_open_methods "")
foreach(_signature IN ITEMS
    "inline PathfindCellInfo *PathfindCellInfo::takeFreeCellInfo("
    "inline PathfindCellInfo *PathfindCellInfo::claimCellInfo("
    "PathfindCellInfo *PathfindCellInfo::getACellInfo("
    "void PathfindCellInfo::releaseACellInfo("
    "inline void PathfindCell::setBlockedByAlly("
    "void PathfindCell::setParentCell("
    "void PathfindCell::setParentCellHierarchical("
    "void PathfindCell::clearParentCell("
    "inline bool PathfindCell::openFreshOnFrontier("
    "inline bool PathfindCell::openDryOnFrontier("
    "Bool PathfindCellList::canReverseSort("
    "inline UnsignedInt PathfindCell::getTotalCostDifference("
    "void PathfindCell::forwardInsertionSortRetailCompatible("
    "void PathfindCell::forwardInsertionSort("
    "void PathfindCell::reverseInsertionSort("
    "bool PathfindCell::beginOpenBuckets("
    "void PathfindCell::finishOpenBuckets("
    "void PathfindCell::putOnSortedOpenList("
    "void PathfindCellList::retireCloseJournal("
    "PathfindCell *PathfindCell::popFrontier("
    "bool PathfindCell::putOnFrontier("
    "void PathfindCell::removeFromOpenList("
    "Int PathfindCell::releaseOpenList("
    "Bool PathfindCell::allocateInfo("
    "void PathfindCell::releaseInfo("
    "void PathfindCell::putOnClosedList("
    "void PathfindCell::removeFromClosedList("
    "Int PathfindCell::releaseClosedList(")
    string(FIND "${_open_source}" "${_signature}" _start)
    if(_start LESS 0)
        message(FATAL_ERROR "Missing live open-list method: ${_signature}")
    endif()
    string(SUBSTRING "${_open_source}" ${_start} -1 _suffix)
    # Production method closing braces occupy column zero; nested ones are indented.
    string(FIND "${_suffix}" "\n}\n" _end)
    if(_end LESS 0)
        message(FATAL_ERROR "Missing open-list method boundary: ${_signature}")
    endif()
    math(EXPR _length "${_end} + 3")
    string(SUBSTRING "${_suffix}" 0 ${_length} _method)
    # These methods exist only in the compact fixture.
    if(_signature STREQUAL "void PathfindCell::releaseInfo(" OR
       _signature STREQUAL "inline bool PathfindCell::openDryOnFrontier(")
        set(_method "#ifdef RTS_HAVE_COMPACT_ROUTE\n${_method}\n#endif")
    endif()
    string(APPEND _open_methods "${_method}\n")
endforeach()
file(WRITE "${OPEN_LIST_BINARY_DIR}/OpenListMethods.inc" "${_open_methods}")
set(_open_accessors "")
foreach(_accessor IN ITEMS getNextOpen getPrevOpen getTotalCost setTotalCost getRouteStep rememberRouteStep)
    string(REGEX MATCH "[^\n]*${_accessor}\\([^\n]*\\)[^\n]*\\{[^\n]*" _line "${_open_header}")
    if(NOT _line)
        message(FATAL_ERROR "Missing live open-list accessor: ${_accessor}")
    endif()
    string(APPEND _open_accessors "${_line}\n")
endforeach()
file(WRITE "${OPEN_LIST_BINARY_DIR}/OpenListAccessors.inc" "${_open_accessors}")
string(REGEX MATCH "[^\n]*UnsignedShort m_totalCost, m_costSoFar;[^\n]*" _costs "${_open_header}")
if(NOT _costs)
    message(FATAL_ERROR "Open-list fixture requires live UnsignedShort cost storage")
endif()
string(REGEX MATCH "[^\n]*UnsignedInt m_openBucketCost:16;[^\n]*" _bucketCost "${_open_header}")
if(NOT _bucketCost)
    message(FATAL_ERROR "Missing insertion key for fixed buckets")
endif()
string(REGEX MATCH "UnsignedInt m_openBucketCost:16" _keyType "${_bucketCost}")
# Preserve the terminator even when the match ends with a CMake list separator.
string(APPEND _costs "\n${_keyType}; // insertion cost\n")
string(REGEX MATCH "UnsignedInt m_routeStep:4" _routeType "${_open_header}")
if(NOT _routeType)
    message(FATAL_ERROR "Missing route heading for fixed buckets")
endif()
string(APPEND _costs "${_routeType};\n")
# Preserve the production masks, allocation and reset code. Redirect only
# the optional bucket allocation so the test can force a real failed migration.
set(_directory_path "${OPEN_LIST_SOURCE_ROOT}/Core/GameEngine/Include/GameLogic/PathfindOpenDirectory.h")
if(NOT CMAKE_SCRIPT_MODE_FILE)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_directory_path}")
endif()
file(READ "${_directory_path}" _directory)
string(REPLACE "std::calloc(" "testBucketCalloc(" _directory "${_directory}")
file(WRITE "${OPEN_LIST_BINARY_DIR}/OpenListDirectory.h" "${_directory}")
file(WRITE "${OPEN_LIST_BINARY_DIR}/OpenListCosts.inc" "${_costs}\n")
if(NOT CMAKE_SCRIPT_MODE_FILE)
    add_executable(core_path_open_list_tests "${CMAKE_CURRENT_LIST_DIR}/OpenListInsertionTest.cpp")
    target_include_directories(core_path_open_list_tests PRIVATE "${OPEN_LIST_BINARY_DIR}")
    # Exercise both runtime branches here and the fixed-only build below.
    target_compile_definitions(core_path_open_list_tests PRIVATE RETAIL_COMPATIBLE_PATHFINDING=1)
    set_target_properties(core_path_open_list_tests PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    add_test(NAME core_path_open_list_tests COMMAND core_path_open_list_tests)
    set_tests_properties(core_path_open_list_tests PROPERTIES TIMEOUT 30)

    add_executable(core_path_open_list_compact_tests "${CMAKE_CURRENT_LIST_DIR}/OpenListInsertionTest.cpp")
    target_include_directories(core_path_open_list_compact_tests PRIVATE "${OPEN_LIST_BINARY_DIR}")
    target_compile_definitions(core_path_open_list_compact_tests PRIVATE
        RETAIL_COMPATIBLE_PATHFINDING=1 RTS_HAVE_COMPACT_ROUTE=1)
    set_target_properties(core_path_open_list_compact_tests PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    add_test(NAME core_path_open_list_compact_tests COMMAND core_path_open_list_compact_tests)
    set_tests_properties(core_path_open_list_compact_tests PROPERTIES TIMEOUT 30)

    # The allocator override disables the index and exercises the exact
    # same ordering, mutation and release sequences on the old sort.
    add_executable(core_path_open_list_fallback_tests "${CMAKE_CURRENT_LIST_DIR}/OpenListInsertionTest.cpp")
    target_include_directories(core_path_open_list_fallback_tests PRIVATE "${OPEN_LIST_BINARY_DIR}")
    target_compile_definitions(core_path_open_list_fallback_tests PRIVATE
        RETAIL_COMPATIBLE_PATHFINDING=0 MEMORYPOOL_OVERRIDE_MALLOC=1)
    set_target_properties(core_path_open_list_fallback_tests PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    add_test(NAME core_path_open_list_fallback_tests COMMAND core_path_open_list_fallback_tests)
    set_tests_properties(core_path_open_list_fallback_tests PROPERTIES TIMEOUT 30)
endif()
