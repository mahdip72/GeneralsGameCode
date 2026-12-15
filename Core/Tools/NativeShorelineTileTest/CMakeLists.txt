add_executable(core_native_shoreline_tile_tests NativeShorelineTileTest.cpp)
target_include_directories(core_native_shoreline_tile_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/Core/GameEngineDevice/Include")
set_target_properties(core_native_shoreline_tile_tests PROPERTIES
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
add_test(NAME core_native_shoreline_tile_tests COMMAND core_native_shoreline_tile_tests)
set_tests_properties(core_native_shoreline_tile_tests PROPERTIES
    TIMEOUT 30 SKIP_RETURN_CODE 77 LABELS "renderer;native;terrain")

# Exercise the shared consumer with faults injected at the native buffer seam.
set(shore_source "${CMAKE_SOURCE_DIR}/Core/GameEngineDevice/Source/W3DDevice/GameClient/BaseHeightMap.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${shore_source}")
file(READ "${shore_source}" shore_body)
string(REPLACE "\r\n" "\n" shore_body "${shore_body}")
string(FIND "${shore_body}" "void BaseHeightMapRenderObjClass::renderShoreLinesSorted(" shore_start)
if(shore_start LESS 0)
    message(FATAL_ERROR "Missing sorted shoreline consumer")
endif()
string(SUBSTRING "${shore_body}" ${shore_start} -1 shore_body)
string(FIND "${shore_body}" "\n}" shore_end)
if(shore_end LESS 0)
    message(FATAL_ERROR "Missing sorted shoreline consumer boundary")
endif()
math(EXPR shore_length "${shore_end} + 2")
string(SUBSTRING "${shore_body}" 0 ${shore_length} shore_body)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/SortedShorelineConsumer.inc" CONTENT "${shore_body}\n")
target_include_directories(core_native_shoreline_tile_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
