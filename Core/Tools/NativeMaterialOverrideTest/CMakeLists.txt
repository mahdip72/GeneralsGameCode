# CPU-only actual-method regression; no title library, GPU or baseline Git ref.
function(add_native_material_override_test target_name title)
    set(generated_dir "${CMAKE_CURRENT_BINARY_DIR}/Generated/${title}")
    set(generated_inputs
        "${generated_dir}/category.inc"
        "${generated_dir}/contracts.inc"
        "${generated_dir}/material-facade.inc"
        "${generated_dir}/material-values.inc"
        "${generated_dir}/mapper.inc"
        "${generated_dir}/owner-material.inc")
    if(title STREQUAL "GeneralsMD")
        list(APPEND generated_inputs "${generated_dir}/mapper-stream.inc")
    endif()
    set(title_source "${CMAKE_SOURCE_DIR}/${title}/Code/Libraries/Source/WWVegas/WW3D2")
    add_custom_command(
        OUTPUT ${generated_inputs} "${generated_dir}/extraction-receipt.json"
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_CURRENT_SOURCE_DIR}/ExtractMethods.ps1"
            -SourceRoot "${CMAKE_SOURCE_DIR}"
            -OutputRoot "${generated_dir}"
            -Title "${title}"
        DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/ExtractMethods.ps1"
            "${CMAKE_SOURCE_DIR}/Core/Libraries/Include/Renderer/RenderGameClient.h"
            "${CMAKE_SOURCE_DIR}/Core/Libraries/Include/Renderer/RenderGameClientNative.h"
            "${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas/WW3D2/nativew3dmeshrenderer.cpp"
            "${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas/WW3D2/nativew3d2.cpp"
            "${title_source}/RenderGameClientNativeTitle.cpp"
            "${title_source}/mapper.cpp"
            "${title_source}/vertmaterial.cpp"
        VERBATIM)
    add_custom_target(${target_name}_extract DEPENDS
        ${generated_inputs} "${generated_dir}/extraction-receipt.json")
    add_executable(${target_name}
        NativeMaterialOverrideTest.cpp
        "${CMAKE_SOURCE_DIR}/Core/Libraries/Source/Renderer/LegacyRenderState.cpp"
        ${generated_inputs})
    set_source_files_properties(${generated_inputs} PROPERTIES
        GENERATED TRUE HEADER_FILE_ONLY TRUE)
    add_dependencies(${target_name} ${target_name}_extract)
    target_include_directories(${target_name} PRIVATE
        "${CMAKE_SOURCE_DIR}/Core/Libraries/Include" "${generated_dir}")
    if(title STREQUAL "Generals")
        target_compile_definitions(${target_name} PRIVATE FIXTURE_GENERALS=1)
    endif()
    set_target_properties(${target_name} PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    add_test(NAME ${target_name} COMMAND ${target_name})
    set_tests_properties(${target_name} PROPERTIES TIMEOUT 30)
endfunction()

# Both source contracts exist even in a single-title product configuration.
add_native_material_override_test(g_native_material_override_tests Generals)
add_native_material_override_test(z_native_material_override_tests GeneralsMD)
if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    add_test(NAME z_native_material_tread_world COMMAND z_native_material_override_tests --tread-world)
    set_tests_properties(z_native_material_tread_world PROPERTIES
        ENVIRONMENT "RTS_ZH_OPTIMIZATIONS=1;RTS_TREAD_WORLD=1;RTS_MESH_VISIT=1"
        TIMEOUT 30 SKIP_RETURN_CODE 77)
    set(tread_env "RTS_ZH_OPTIMIZATIONS=1;RTS_COMMAND_STREAM=1;RTS_OWNER_STREAM=1;RTS_OWNER_VIEW=1")
    add_test(NAME z_native_tread_stream COMMAND z_native_material_override_tests --tread-stream enabled)
    set_tests_properties(z_native_tread_stream PROPERTIES ENVIRONMENT "RTS_TREAD_STREAM=1"
        TIMEOUT 30 SKIP_RETURN_CODE 77)
    add_test(NAME z_native_tread_stream_disabled COMMAND z_native_material_override_tests --tread-stream disabled)
    set_tests_properties(z_native_tread_stream_disabled PROPERTIES ENVIRONMENT "RTS_TREAD_STREAM=0"
        TIMEOUT 30 SKIP_RETURN_CODE 77)
    foreach(option IN ITEMS TREAD_MATERIAL MAP_WRITES MAPPER_STREAM OWNER_VIEW ZH_OPTIMIZATIONS)
        add_test(NAME z_native_tread_stream_without_${option}
            COMMAND z_native_material_override_tests --tread-stream disabled)
        set_tests_properties(z_native_tread_stream_without_${option} PROPERTIES
            ENVIRONMENT "RTS_TREAD_STREAM=1;RTS_${option}=0" TIMEOUT 30 SKIP_RETURN_CODE 77)
    endforeach()
    add_test(NAME z_native_tread_material_unstreamed
        COMMAND z_native_material_override_tests --tread-material unstreamed)
    set_tests_properties(z_native_tread_material_unstreamed PROPERTIES
        ENVIRONMENT "${tread_env};RTS_TREAD_MATERIAL=1;RTS_MAPPER_STREAM=0"
        TIMEOUT 30 SKIP_RETURN_CODE 77)
    foreach(mode IN ITEMS enabled default disabled)
        set(value "")
        if(mode STREQUAL "enabled")
            set(value "1")
        elseif(mode STREQUAL "disabled")
            set(value "0")
        endif()
        add_test(NAME z_native_mapper_callback_${mode}
            COMMAND z_native_material_override_tests --mapper-callback ${mode})
        add_test(NAME z_native_tread_material_${mode}
            COMMAND z_native_material_override_tests --tread-material ${mode})
        set_tests_properties(z_native_tread_material_${mode} PROPERTIES
            ENVIRONMENT "${tread_env};RTS_TREAD_MATERIAL=${value};RTS_MAPPER_STREAM=1"
            TIMEOUT 30 SKIP_RETURN_CODE 77)
        set_tests_properties(z_native_mapper_callback_${mode} PROPERTIES
            ENVIRONMENT "RTS_ZH_OPTIMIZATIONS=1;RTS_COMMAND_STREAM=1;RTS_OWNER_STREAM=1;RTS_OWNER_VIEW=1;RTS_MAPPER_STREAM=${value}"
            TIMEOUT 30 SKIP_RETURN_CODE 77)
    endforeach()
endif()
