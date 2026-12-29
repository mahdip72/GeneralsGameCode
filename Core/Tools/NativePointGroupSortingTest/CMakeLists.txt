# CPU-only regression of the actual point-group sorted-quad submission helper,
# facade/owner admission, and native sorter. The line-group fixture supplies the
# modeled owner and recording sink; it is included, not modified.
set(generated_dir "${CMAKE_CURRENT_BINARY_DIR}/Generated")
set(generated_inputs
    "${generated_dir}/linegroup.inc"
    "${generated_dir}/command-helpers.inc"
    "${generated_dir}/command-facade.inc"
    "${generated_dir}/owner-sorted.inc"
    "${generated_dir}/particle-batch-guard.inc"
    "${generated_dir}/particle-visit.inc"
    "${generated_dir}/particle-lookup.inc"
    "${generated_dir}/particle-resume.inc"
    "${generated_dir}/emitter-commands.inc"
    "${generated_dir}/pointgroup-submit.inc"
    "${generated_dir}/pointgroup-failure.inc")
set(native_source "${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas/WW3D2")
set(title_source "${CMAKE_SOURCE_DIR}/GeneralsMD/Code/Libraries/Source/WWVegas/WW3D2")
set(line_fixture "${CMAKE_SOURCE_DIR}/Core/Tools/NativeLineGroupSortingTest")
add_custom_command(
    OUTPUT ${generated_inputs} "${generated_dir}/extraction-receipt.json"
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File "${line_fixture}/ExtractMethods.ps1"
        -SourceRoot "${CMAKE_SOURCE_DIR}" -OutputRoot "${generated_dir}"
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File "${CMAKE_CURRENT_SOURCE_DIR}/ExtractSubmit.ps1"
        -SourceRoot "${CMAKE_SOURCE_DIR}" -OutputRoot "${generated_dir}"
    DEPENDS
        "${line_fixture}/ExtractMethods.ps1"
        "${CMAKE_CURRENT_SOURCE_DIR}/ExtractSubmit.ps1"
        "${title_source}/linegrp.cpp" "${title_source}/linegrp.h"
        "${native_source}/pointgr.cpp"
        "${native_source}/streakRender.cpp"
        "${CMAKE_SOURCE_DIR}/Core/GameEngineDevice/Source/W3DDevice/GameClient/W3DParticleSys.cpp"
        "${native_source}/nativew3dgameclientcommands.cpp"
        "${native_source}/nativew3d2.cpp"
        "${CMAKE_SOURCE_DIR}/Core/Libraries/Include/Renderer/RenderGameClient.h"
        "${CMAKE_SOURCE_DIR}/Core/Libraries/Include/Renderer/RenderGameClientNative.h"
    VERBATIM)
add_custom_target(core_native_pointgroup_sorting_extract DEPENDS
    ${generated_inputs} "${generated_dir}/extraction-receipt.json")
add_executable(core_native_pointgroup_sorting_tests
    NativePointGroupSortingTest.cpp "${native_source}/nativew3dsorting.cpp"
    ${generated_inputs})
set_source_files_properties(${generated_inputs} PROPERTIES GENERATED TRUE HEADER_FILE_ONLY TRUE)
add_dependencies(core_native_pointgroup_sorting_tests core_native_pointgroup_sorting_extract)
target_include_directories(core_native_pointgroup_sorting_tests PRIVATE
    "${native_source}" "${generated_dir}")
target_link_libraries(core_native_pointgroup_sorting_tests PRIVATE
    core_renderer core_task_runtime core_utility_no_pch)
set_target_properties(core_native_pointgroup_sorting_tests PROPERTIES
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
add_test(NAME core_native_pointgroup_sorting_tests COMMAND core_native_pointgroup_sorting_tests)
set_tests_properties(core_native_pointgroup_sorting_tests PROPERTIES
    TIMEOUT 90 LABELS "renderer;native;particle;sorting")
if(MSVC AND NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "ARM")
    add_test(NAME core_native_particle_title_defaults
        COMMAND core_native_pointgroup_sorting_tests --particle-defaults CONFIGURATIONS Release)
    set_tests_properties(core_native_particle_title_defaults PROPERTIES
        TIMEOUT 30 LABELS "renderer;native;particle")
endif()
