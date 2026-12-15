add_executable(core_native_shoreline_tile_tests NativeShorelineTileTest.cpp)
target_include_directories(core_native_shoreline_tile_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/Core/GameEngineDevice/Include")
set_target_properties(core_native_shoreline_tile_tests PROPERTIES
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
add_test(NAME core_native_shoreline_tile_tests COMMAND core_native_shoreline_tile_tests)
set_tests_properties(core_native_shoreline_tile_tests PROPERTIES
    TIMEOUT 30 SKIP_RETURN_CODE 77 LABELS "renderer;native;terrain")
