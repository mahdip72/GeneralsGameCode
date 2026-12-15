add_executable(core_pathfind_line_admission_cache_tests PathfindLineAdmissionCacheTest.cpp)
# Compile the generic production walker alongside the optimized ground walk.
set(_path_source "${CMAKE_SOURCE_DIR}/Core/GameEngine/Source/GameLogic/AI/AIPathfind.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_path_source}")
file(READ "${_path_source}" _path_text)
string(REPLACE "\r\n" "\n" _path_text "${_path_text}")
string(FIND "${_path_text}" "template <class Visit>\nstatic Int walkPathfindLine(" _start REVERSE)
if(_start LESS 0)
    message(FATAL_ERROR "Missing production pathfinding line walker")
endif()
string(SUBSTRING "${_path_text}" ${_start} -1 _walk)
string(FIND "${_walk}" "\n}\n" _end)
string(FIND "${_walk}" "Visit visit, void *userData)\n{" _definition)
if(_end LESS 0 OR _definition LESS 0 OR _definition GREATER _end)
    message(FATAL_ERROR "Missing production line walker definition")
endif()
math(EXPR _length "${_end} + 3")
string(SUBSTRING "${_walk}" 0 ${_length} _walk)
# This isolated C++98 target does not include the engine's compatibility defines.
string(REPLACE "nullptr" "NULL" _walk "${_walk}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/PathfindLineWalk.inc" "${_walk}")
target_include_directories(core_pathfind_line_admission_cache_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(core_pathfind_line_admission_cache_tests PRIVATE TEST_PRODUCTION_LINE_WALK=1)
target_include_directories(core_pathfind_line_admission_cache_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/Core/GameEngine/Include"
)
set_target_properties(core_pathfind_line_admission_cache_tests PROPERTIES
    CXX_STANDARD 98
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)
add_test(NAME core_pathfind_line_admission_cache_tests
    COMMAND core_pathfind_line_admission_cache_tests
)
