add_executable(core_renderer_contract_tests
    RendererContractTest.cpp
)

if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_sources(core_renderer_contract_tests PRIVATE
        LegacyResetResourceTest.cpp
        LegacyAsyncFramePolicyTest.cpp
        LegacyAsyncBridgeCompletionTest.cpp
        LegacyWaveShaderContractTest.cpp
        LegacyShaderAssetContractTest.cpp)

    # Compile the actual reset/publication methods against device-free doubles
    # so failed HRESULTs and retained COM references are exercised, not
    # source-matched.  These fragments are deliberately an x86-only fixture;
    # the native x64 contract tests must not parse compatibility sources.
    function(renderer_reset_source_fragment output source start_marker end_marker)
        set(source "${CMAKE_SOURCE_DIR}/${source}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
        file(READ "${source}" contents)
        string(REPLACE "\r\n" "\n" contents "${contents}")
        string(FIND "${contents}" "${start_marker}" start)
        if(start LESS 0)
            message(FATAL_ERROR "Renderer reset test start marker missing in ${source}")
        endif()
        string(SUBSTRING "${contents}" ${start} -1 fragment)
        string(FIND "${fragment}" "${end_marker}" end)
        if(end LESS 0)
            message(FATAL_ERROR "Renderer reset test end marker missing in ${source}")
        endif()
        string(SUBSTRING "${fragment}" 0 ${end} fragment)
        set(${output} "${fragment}" PARENT_SCOPE)
    endfunction()

    renderer_reset_source_fragment(async_service_methods
        Core/LegacyRenderer/WWVegas/WW3D2/d3d11legacybridge.cpp
        "\tvoid Service_Render_Completions()" "\n\tRenderResult End_Threaded_Frame(")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/LegacyAsyncServiceMethods.inc"
        "${async_service_methods}\n")

    renderer_reset_source_fragment(reset_methods
        Core/LegacyRenderer/WWVegas/WW3D2/dx8wrapper.cpp
        "bool DX8Wrapper::Reset_Device(" "void DX8Wrapper::Release_Device()")
    renderer_reset_source_fragment(buffer_methods
        Core/LegacyRenderer/WWVegas/WW3D2/dx8wrapper.cpp
        "void DX8Wrapper::Track_DX8_Vertex_Buffer(" "HRESULT DX8Wrapper::Draw_DX8_Indexed_Primitive(")
    renderer_reset_source_fragment(texture_release
        Core/LegacyRenderer/WWVegas/WW3D2/texture_legacy.cpp
        "void TextureBaseClass::Release_D3D_Texture()" "void TextureBaseClass::Invalidate_Old_Unused_Textures(")
    renderer_reset_source_fragment(texture_set
        Core/LegacyRenderer/WWVegas/WW3D2/texture_legacy.cpp
        "void TextureBaseClass::Set_D3D_Base_Texture(" "void TextureBaseClass::Load_Locked_Surface()")
    renderer_reset_source_fragment(texture_apply
        Core/LegacyRenderer/WWVegas/WW3D2/texture_legacy.cpp
        "void TextureClass::Apply_New_Surface\n" "void TextureClass::Apply(unsigned int stage)")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/LegacyResetMethods.inc"
        "${reset_methods}\n${buffer_methods}\n${texture_release}\n${texture_set}\n${texture_apply}\n")

    # Exercise the real scene acceptance and HRESULT mapping, including queued
    # native frames, without starting a game or requiring a graphics device.
    renderer_reset_source_fragment(frame_result_mapping
        Core/LegacyRenderer/WWVegas/WW3D2/dx8wrapper.cpp
        "HRESULT Render_Result_To_HRESULT(" "bool Record_Unavailable_Visible_Submission(")
    renderer_reset_source_fragment(end_scene_method
        Core/LegacyRenderer/WWVegas/WW3D2/dx8wrapper.cpp
        "void DX8Wrapper::End_Scene(bool flip_frames)" "void DX8Wrapper::Flip_To_Primary()")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/LegacyAsyncFrameMethods.inc"
        "${frame_result_mapping}\n${end_scene_method}\n")

    # Exercise completion-time target retention and cache rebinding using the
    # production bridge methods, independently of a real graphics device.
    renderer_reset_source_fragment(async_target_methods
        Core/LegacyRenderer/WWVegas/WW3D2/d3d11legacybridge.cpp
        "\tIDirect3DSurface8 *Retain_Target_Surface(" "\n\tvoid Service_Render_Completions()")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/LegacyAsyncTargetMethods.inc"
        "${async_target_methods}\n")

    # Exercise the unchanged wave shader call block against a recording
    # creator.  This keeps the asset/declaration boundary behavioral rather
    # than reducing the regression to a source-text search.
    renderer_reset_source_fragment(wave_shader_calls
        Core/GameEngineDevice/Source/W3DDevice/GameClient/Water/W3DWater.cpp
        "\t\t// The shader seam"
        "\n\t\tREF_PTR_RELEASE(m_pReflectionTexture);")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/LegacyWaveShaderCalls.inc"
        "${wave_shader_calls}\n")

    # Run both title loaders with controlled provider/device failures. These
    # are the production definitions, not a reimplementation of the loader.
    renderer_reset_source_fragment(generals_shader_asset_method
        Core/LegacyRenderer/Generals/WW3D2/RenderGameClientLegacy.cpp
        "HRESULT CreateLegacyD3DShader(" "RenderResult SetGameShaderCullInverted(")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/GeneralsLegacyShaderAssetMethods.inc"
        "${generals_shader_asset_method}\n")
    renderer_reset_source_fragment(zerohour_shader_asset_method
        Core/LegacyRenderer/GeneralsMD/WW3D2/RenderGameClientLegacy.cpp
        "HRESULT CreateLegacyD3DShader(" "RenderResult SetGameShaderCullInverted(")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/ZeroHourLegacyShaderAssetMethods.inc"
        "${zerohour_shader_asset_method}\n")
endif()

target_link_libraries(core_renderer_contract_tests PRIVATE core_renderer)
target_compile_definitions(core_renderer_contract_tests PRIVATE
    RTS_SOURCE_ROOT="${CMAKE_SOURCE_DIR}")
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_link_libraries(core_renderer_contract_tests PRIVATE d3d8lib)
    target_compile_definitions(core_renderer_contract_tests PRIVATE
        RTS_RENDERER_RESET_TEST_LEGACY_FRAGMENT=1
        RTS_RENDERER_WAVE_SHADER_CONTRACT_TEST=1
        RTS_RENDERER_SHADER_ASSET_CONTRACT_TEST=1)
    target_include_directories(core_renderer_contract_tests BEFORE PRIVATE
        ${CMAKE_SOURCE_DIR}/Core/LegacyRenderer/WWVegas
        ${CMAKE_SOURCE_DIR}/Core/LegacyRenderer/WWVegas/WW3D2
        ${CMAKE_SOURCE_DIR}/Core/LegacyRenderer/GameEngineDevice/Include)
else()
    target_compile_definitions(core_renderer_contract_tests PRIVATE
        RTS_RENDERER_NATIVE_CONTRACT_ONLY=1)
endif()
if(TARGET core_ww3d2_native)
    target_link_libraries(core_renderer_contract_tests PRIVATE
        core_ww3d2_native
    )
endif()

target_include_directories(core_renderer_contract_tests PRIVATE
    ${CMAKE_CURRENT_BINARY_DIR}
    ${CMAKE_SOURCE_DIR}/Core/GameEngine/Include
    ${CMAKE_SOURCE_DIR}/Core/GameEngineDevice/Include
    ${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas
    ${CMAKE_SOURCE_DIR}/Dependencies/Utility
)

if(IS_VS6_BUILD)
    target_link_libraries(core_renderer_contract_tests PRIVATE stlport)
    set_target_properties(core_renderer_contract_tests PROPERTIES
        CXX_STANDARD 98
        CXX_STANDARD_REQUIRED YES
        CXX_EXTENSIONS NO
    )
else()
    set_target_properties(core_renderer_contract_tests PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED YES
        CXX_EXTENSIONS NO
    )
endif()

add_test(NAME core_renderer_contract_tests
    COMMAND core_renderer_contract_tests
)
set_tests_properties(core_renderer_contract_tests PROPERTIES TIMEOUT 30)
add_test(NAME core_transform_constant_arena_policy_tests
    COMMAND core_renderer_contract_tests --constant-arena-policy)
set_tests_properties(core_transform_constant_arena_policy_tests PROPERTIES TIMEOUT 30)

add_executable(core_game_rigid_draw_batch_tests GameRigidDrawBatchTest.cpp)
target_link_libraries(core_game_rigid_draw_batch_tests PRIVATE core_renderer)
set_target_properties(core_game_rigid_draw_batch_tests PROPERTIES
    CXX_STANDARD 98 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
add_test(NAME core_game_rigid_draw_batch_tests COMMAND core_game_rigid_draw_batch_tests)
set_tests_properties(core_game_rigid_draw_batch_tests PROPERTIES TIMEOUT 30)
if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    target_compile_features(core_game_rigid_draw_batch_tests PRIVATE cxx_std_20)
    function(add_mapper_stream_case mode value view)
        set(name "core_game_mapper_stream_${mode}")
        add_test(NAME ${name} COMMAND core_game_rigid_draw_batch_tests --mapper-stream "${mode}")
        set_tests_properties(${name} PROPERTIES
            ENVIRONMENT "RTS_ZH_OPTIMIZATIONS=1;RTS_COMMAND_STREAM=1;RTS_OWNER_STREAM=1;RTS_OWNER_VIEW=${view};RTS_MAPPER_STREAM=${value}"
            TIMEOUT 30 SKIP_RETURN_CODE 77 LABELS "renderer;native;mapper")
    endfunction()
    add_mapper_stream_case(on 1 1)
    add_mapper_stream_case(off 0 1)
    add_mapper_stream_case(invalid 10 1)
    add_mapper_stream_case(no_title 1 1)
    add_mapper_stream_case(no_view 1 0)
    add_mapper_stream_case(default "" 1)
endif()

if(NOT IS_VS6_BUILD)
    add_executable(core_shadow_resident_upload_tests ShadowResidentUploadTest.cpp)
    target_include_directories(core_shadow_resident_upload_tests PRIVATE
        "${CMAKE_SOURCE_DIR}/Core/Libraries/Include")
    set_target_properties(core_shadow_resident_upload_tests PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    add_test(NAME core_shadow_resident_upload_tests COMMAND core_shadow_resident_upload_tests)
    set_tests_properties(core_shadow_resident_upload_tests PROPERTIES TIMEOUT 30)

    add_executable(core_rigid_range_packing_tests RigidRangePackingTest.cpp)
    target_include_directories(core_rigid_range_packing_tests PRIVATE
        "${CMAKE_SOURCE_DIR}/Core/Libraries/Include")
    set_target_properties(core_rigid_range_packing_tests PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    add_test(NAME core_rigid_range_packing_tests COMMAND core_rigid_range_packing_tests)
    set_tests_properties(core_rigid_range_packing_tests PROPERTIES TIMEOUT 30)
endif()

if(WIN32 AND NOT IS_VS6_BUILD)

    # Production collector with a recording driver; no graphics device.
    add_executable(core_d3d11_gpu_frame_timing_tests
        D3D11GpuFrameTimingTest.cpp)
    set_target_properties(core_d3d11_gpu_frame_timing_tests PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    add_test(NAME core_d3d11_gpu_frame_timing_tests
        COMMAND core_d3d11_gpu_frame_timing_tests)
    set_tests_properties(core_d3d11_gpu_frame_timing_tests PROPERTIES TIMEOUT 30)

    # Actual-Present clocks remain independent of GPU query sampling.
    add_executable(core_native_present_frame_timing_tests
        PresentFrameTimingTest.cpp)
    set_target_properties(core_native_present_frame_timing_tests PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    add_test(NAME core_native_present_frame_timing_tests
        COMMAND core_native_present_frame_timing_tests)
    set_tests_properties(core_native_present_frame_timing_tests PROPERTIES TIMEOUT 30)

    # Execute the production sampler lifetime methods and their real gather/
    # bind callsites against a recording device. Missing or duplicate markers
    # fail configuration; the generated proof records exact normalized bodies.
    set(d3d11_sampler_source
        "${CMAKE_SOURCE_DIR}/Core/Libraries/Source/Renderer/D3D11RenderDevice.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${d3d11_sampler_source}")
    file(READ "${d3d11_sampler_source}" d3d11_sampler_contents)
    string(REPLACE "\r\n" "\n" d3d11_sampler_contents "${d3d11_sampler_contents}")
    file(SHA256 "${d3d11_sampler_source}" d3d11_sampler_source_hash)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/D3D11SamplerSourceProof.txt"
        "source=${d3d11_sampler_source}\nsource_sha256=${d3d11_sampler_source_hash}\n")
    function(d3d11_sampler_fragment name start_marker end_marker)
        string(FIND "${d3d11_sampler_contents}" "${start_marker}" start)
        if(start LESS 0)
            message(FATAL_ERROR "D3D11 sampler fixture start marker missing: ${name}")
        endif()
        string(SUBSTRING "${d3d11_sampler_contents}" ${start} -1 fragment)
        string(LENGTH "${start_marker}" marker_length)
        string(SUBSTRING "${fragment}" ${marker_length} -1 remainder)
        string(FIND "${remainder}" "${start_marker}" duplicate)
        if(NOT duplicate LESS 0)
            message(FATAL_ERROR "D3D11 sampler fixture marker duplicated: ${name}")
        endif()
        string(FIND "${fragment}" "${end_marker}" end)
        if(end LESS 0)
            message(FATAL_ERROR "D3D11 sampler fixture end marker missing: ${name}")
        endif()
        string(SUBSTRING "${fragment}" 0 ${end} fragment)
        string(SHA256 fragment_hash "${fragment}")
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/${name}.inc"
            "// Production source body SHA256: ${fragment_hash}\n${fragment}\n")
        file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/D3D11SamplerSourceProof.txt"
            "${name}_sha256=${fragment_hash}\n")
    endfunction()
    d3d11_sampler_fragment(D3D11SamplerConstants
        "const unsigned int STATE_CACHE_CAPACITY ="
        "\nconst unsigned int TRANSFORM_CONSTANT_BUFFER_COUNT")
    d3d11_sampler_fragment(D3D11SamplerEntry
        "struct SamplerStateEntry" "\nstruct InputLayoutEntry")
    d3d11_sampler_fragment(D3D11SamplerSerial
        "\tunsigned int nextStateUseSerial()" "\n\tbool evictBlendState()")
    d3d11_sampler_fragment(D3D11SamplerEviction
        "\tbool evictSamplerState(" "\n\tbool evictInputLayout()")
    d3d11_sampler_fragment(D3D11SamplerLookup
        "\tHRESULT findOrCreateSamplerState(" "\n\tstatic LegacyVertexLayout rigidVertexLayout(")
    d3d11_sampler_fragment(D3D11SamplerGatherCall
        "\t\t\t\tresult = findOrCreateSamplerState(samplerDescriptor,"
        "\n\t\t\t}\n\t\t}")
    d3d11_sampler_fragment(D3D11SamplerBindCall
        "\t\tif (hasTextures && (forcePipeline || !m_pipelineHasTextures ||"
        "\n\t\tm_boundBlendDescriptor =")

    if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND MSVC_CXX_ARCHITECTURE_ID STREQUAL "x64")
        # Run the actual constant publication/reset methods against a recording
        # context, including failed Map and the whole-block equality shortcut.
        d3d11_sampler_fragment(D3D11NormalConstants
            "struct LegacyTransformConstants" "\nstruct PresentationColorConstants")
        d3d11_sampler_fragment(D3D11DomainResult
            "RenderResult TranslateResult(" "\nHRESULT TranslateInjectedFault(")
        d3d11_sampler_fragment(D3D11NormalMultiply
            "using detail::MultiplyMatrices;" "\nbool IsSeaWaveVertexLayout(")
        d3d11_sampler_fragment(D3D11ReuseLayoutEquality
            "bool EqualVertexLayouts(const LegacyVertexLayout &left," "\nunsigned int LegacyVertexLayoutFlags(")
        d3d11_sampler_fragment(D3D11RigidVertexLayout
            "\tstatic LegacyVertexLayout rigidVertexLayout(bool hasDiffuse = true)" "\n\tstatic HRESULT buildNativeInputElements(")
        d3d11_sampler_fragment(D3D11InstancedDomainSetter
            "\tvirtual RenderResult setLegacyStateForInstancedDraw(" "\n\tRenderResult setLegacyStateForLayoutInternal(")
        d3d11_sampler_fragment(D3D11LayoutSetter
            "\tvirtual RenderResult setLegacyStateForLayout(" "\n\tvirtual RenderResult setLegacyStateForInstancedDraw(")
        d3d11_sampler_fragment(D3D11LegacyLayoutHelpers
            "bool EqualVertexLayouts(const LegacyVertexLayout &left," "\nbool HasBlendVertexSemantics(")
        d3d11_sampler_fragment(D3D11LegacyLayoutFlagConstants
            "const unsigned int LEGACY_VERTEX_LAYOUT_PRETRANSFORMED =" "const unsigned int MAX_TEXTURE_REFRESH_SUBRESOURCES =")
        d3d11_sampler_fragment(D3D11InstancedWorldAdmissionType
            "\tstruct InstancedWorldAdmission" "\n\tvirtual RenderResult setLegacyState(")
        d3d11_sampler_fragment(D3D11InstancedConstantUpdate
            "\tHRESULT updateTransformConstants(" "\n\tvoid releaseNativeSlot(")
        d3d11_sampler_fragment(D3D11InstancedReuse
            "\tbool tryReuseInstancedConstants(" "\n\tstatic bool useInstancedConstantDomain()")
        d3d11_sampler_fragment(D3D11NormalPublication
            "\tstatic bool useInstancedConstantDomain()" "\n\tvoid releaseNativeSlot(")
        d3d11_sampler_fragment(D3D11InstancedDomainRefresh
            "\tRenderResult refreshTransformConstantsForDraw(" "\n\tvoid cacheLegacyState(")
        d3d11_sampler_fragment(D3D11DomainSetterPrefix
            "\tvirtual RenderResult setLegacyState(" "\n\t\tif (state.pipeline.ambientMaterialSource >")
        d3d11_sampler_fragment(D3D11BlendTranslation
            "D3D11_BLEND TranslateBlend(RenderBlendFactor" "\nD3D11_STENCIL_OP TranslateStencilOperation(")
        d3d11_sampler_fragment(D3D11BlendStageCount
            "unsigned int CountActiveFixedFunctionStages(" "\nbool CanDisableLegacyPixelShader(")
        d3d11_sampler_fragment(D3D11BlendEligibility
            "\tbool canReuseOrdinaryBlendInputs(" "\n\tstruct InstancedWorldAdmission")
        d3d11_sampler_fragment(D3D11BlendDispatch
            "\t\tif (state.pipeline.ambientMaterialSource >" "\n\t\tD3D11_DEPTH_STENCIL_DESC depthDescriptor;")
        d3d11_sampler_fragment(D3D11DomainCacheState
            "\tvoid cacheLegacyState(" "\n\tvoid invalidatePipelineBindings()")
        d3d11_sampler_fragment(D3D11OriginalWorldAdmission
            "\tbool validateOriginalInstancedWorld(" "\n\tHRESULT updateTransformConstants(")
        d3d11_sampler_fragment(D3D11NormalBeginFrame
            "\tvirtual RenderResult beginFrame()" "\n\tvirtual RenderResult updateBuffer(")
        d3d11_sampler_fragment(D3D11NormalInvalidation
            "\tvoid invalidatePipelineBindings()" "\n\tvoid markTextureBindingsEmpty()")
        add_executable(core_d3d11_normal_matrix_cache_tests
            D3D11NormalMatrixCacheContractTest.cpp)
        target_include_directories(core_d3d11_normal_matrix_cache_tests PRIVATE
            "${CMAKE_CURRENT_BINARY_DIR}"
            "${CMAKE_SOURCE_DIR}/Core/Libraries/Source/Renderer")
        target_link_libraries(core_d3d11_normal_matrix_cache_tests PRIVATE core_renderer)
        set_target_properties(core_d3d11_normal_matrix_cache_tests PROPERTIES
            CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
        add_test(NAME core_d3d11_normal_matrix_cache_tests
            COMMAND core_d3d11_normal_matrix_cache_tests)
        set_tests_properties(core_d3d11_normal_matrix_cache_tests PROPERTIES TIMEOUT 30)
    endif()

    # Supplement real-backend pixel/lifecycle coverage with the exact buffer
    # update method against a recording Map double, exposing private mirror
    # bytes and failed-map boundaries without a new production debug API.
    d3d11_sampler_fragment(D3D11BufferRangeMethods
        "enum ResourceKind" "\nRenderResult TranslateResult(")
    d3d11_sampler_fragment(D3D11BufferResourceSlot
        "struct ResourceSlot" "\nstruct LegacyTransformConstants")
    d3d11_sampler_fragment(D3D11BufferAdvanceVersion
        "\tvoid advanceBufferContentVersion(" "\n\tstatic bool isElementRangeWithinBuffer(")
    d3d11_sampler_fragment(D3D11BufferUpdateResource
        "\tvirtual RenderResult updateBufferResource(" "\n\tvirtual RenderResult clear(")
    add_executable(core_d3d11_buffer_discard_contract_tests
        D3D11BufferDiscardContractTest.cpp)
    target_include_directories(core_d3d11_buffer_discard_contract_tests PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(core_d3d11_buffer_discard_contract_tests PRIVATE core_renderer)
    set_target_properties(core_d3d11_buffer_discard_contract_tests PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    add_test(NAME core_d3d11_buffer_discard_contract_tests
        COMMAND core_d3d11_buffer_discard_contract_tests)
    set_tests_properties(core_d3d11_buffer_discard_contract_tests PROPERTIES TIMEOUT 30)

    add_executable(core_d3d11_sampler_rollover_tests
        D3D11SamplerRolloverTest.cpp)
    target_include_directories(core_d3d11_sampler_rollover_tests PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(core_d3d11_sampler_rollover_tests PRIVATE core_renderer)
    set_target_properties(core_d3d11_sampler_rollover_tests PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    add_test(NAME core_d3d11_sampler_rollover_tests
        COMMAND core_d3d11_sampler_rollover_tests)
    set_tests_properties(core_d3d11_sampler_rollover_tests PROPERTIES TIMEOUT 30)

    # Exercise the actual backend without pulling the WW3D library into this
    # focused validation/performance fixture.
    add_executable(core_d3d11_index_validation_tests
        D3D11IndexedValidationTest.cpp)
    target_link_libraries(core_d3d11_index_validation_tests PRIVATE core_renderer)
    set_target_properties(core_d3d11_index_validation_tests PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    add_test(NAME core_d3d11_index_validation_tests
        COMMAND core_d3d11_index_validation_tests)
    set_tests_properties(core_d3d11_index_validation_tests PROPERTIES TIMEOUT 30)
    add_test(NAME core_d3d11_transform_product_tests
        COMMAND core_d3d11_index_validation_tests --transform-products)
    add_test(NAME core_d3d11_shadow_batch_tests
        COMMAND core_d3d11_index_validation_tests --shadow-batch)
    set_tests_properties(core_d3d11_shadow_batch_tests PROPERTIES TIMEOUT 30)
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        add_test(NAME core_d3d11_rigid_range_proof
            COMMAND core_d3d11_index_validation_tests --rigid-range-proof)
        set_tests_properties(core_d3d11_rigid_range_proof PROPERTIES
            TIMEOUT 30 SKIP_RETURN_CODE 77 ENVIRONMENT "RTS_ZH_OPTIMIZATIONS=1"
            LABELS "renderer;rigid-instancing")
        add_test(NAME core_d3d11_shadow_defaults
            COMMAND core_d3d11_index_validation_tests --shadow-defaults)
        set_tests_properties(core_d3d11_shadow_defaults PROPERTIES
            TIMEOUT 30 SKIP_RETURN_CODE 77 LABELS "renderer;native;shadow;defaults"
            ENVIRONMENT_MODIFICATION "RTS_ZH_OPTIMIZATIONS=unset:;RTS_SHADOW_STREAM=unset:;RTS_SHADOW_IMMUTABLE_RUNS=unset:;RTS_VOLUME_PLAN=unset:")
    endif()
    add_test(NAME core_d3d11_constant_arena_tests
        COMMAND core_d3d11_index_validation_tests --constant-arena)
    set_tests_properties(core_d3d11_constant_arena_tests PROPERTIES TIMEOUT 30)

    add_executable(core_d3d11_instancing_parity_tests
        D3D11InstancingParityTest.cpp)
    target_link_libraries(core_d3d11_instancing_parity_tests PRIVATE core_renderer user32)
    set_target_properties(core_d3d11_instancing_parity_tests PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    option(RTS_BUILD_D3D11_HARDWARE_TESTS
        "Register D3D11 tests requiring a physical hardware adapter" OFF)
    if(RTS_BUILD_D3D11_HARDWARE_TESTS)
        add_test(NAME d3d11_instancing_parity
            COMMAND core_d3d11_instancing_parity_tests)
        set_tests_properties(d3d11_instancing_parity PROPERTIES
            TIMEOUT 60 LABELS "renderer;gpu;hardware;rigid-instancing")
        if(CMAKE_SIZEOF_VOID_P EQUAL 8)
            add_test(NAME d3d11_rigid_range_reuse
                COMMAND core_d3d11_instancing_parity_tests --reuse-rigid-ranges)
            set_tests_properties(d3d11_rigid_range_reuse PROPERTIES
                TIMEOUT 120 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE
                ENVIRONMENT "RTS_ZH_OPTIMIZATIONS=1;RTS_RIGID_RANGE_REUSE=1"
                LABELS "renderer;gpu;hardware;rigid-instancing")
        endif()
    endif()
endif()

add_test(NAME core_w3d_video_buffer_format_selection_tests
    COMMAND core_renderer_contract_tests --w3d-video-buffer-format-selection
)
set_tests_properties(core_w3d_video_buffer_format_selection_tests PROPERTIES
    TIMEOUT 30
)

# The fixture calls the shared production interval selector and existing
# quaternion math. All three interpolation entrypoints in both titles must
# remain connected to that selector; this supplements, not replaces, execution.
if(WIN32)
    # Execute each title's actual orientation invalidation block, including
    # the normalized CNC3 and near-light branches, with production WWMath.
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/ShadowOrientationSourceProof.txt" "")
    foreach(shadow_title Generals GeneralsMD)
        set(shadow_source "${CMAKE_SOURCE_DIR}/${shadow_title}/Code/GameEngineDevice/Source/W3DDevice/GameClient/Shadow/W3DVolumetricShadow.cpp")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${shadow_source}")
        file(READ "${shadow_source}" shadow_contents)
        string(REPLACE "\r\n" "\n" shadow_contents "${shadow_contents}")
        if(shadow_title STREQUAL "GeneralsMD")
            set(shadow_marker "#ifdef CNC3 //(gth) numerical error requires")
        else()
            set(shadow_marker "#ifdef ASSUME_NEAR_LIGHTSOURCE")
        endif()
        string(FIND "${shadow_contents}" "${shadow_marker}" shadow_start)
        if(shadow_start LESS 0)
            message(FATAL_ERROR "Shadow orientation start missing: ${shadow_title}")
        endif()
        string(SUBSTRING "${shadow_contents}" ${shadow_start} -1 shadow_body)
        string(LENGTH "${shadow_marker}" shadow_marker_length)
        string(SUBSTRING "${shadow_body}" ${shadow_marker_length} -1 shadow_remainder)
        string(FIND "${shadow_remainder}" "${shadow_marker}" shadow_duplicate)
        if(NOT shadow_duplicate LESS 0)
            message(FATAL_ERROR "Shadow orientation start duplicated: ${shadow_title}")
        endif()
        if(shadow_title STREQUAL "GeneralsMD")
            string(FIND "${shadow_body}" "\n\tmeshXform->Get_Translation(&objectCenter);" shadow_end)
        else()
            string(FIND "${shadow_body}" "\n\t// get the light" shadow_end)
        endif()
        if(shadow_end LESS 0)
            message(FATAL_ERROR "Shadow orientation end missing: ${shadow_title}")
        endif()
        string(SUBSTRING "${shadow_body}" 0 ${shadow_end} shadow_body)
        string(REGEX MATCH "const Real cosAngleToCare = [^\n]+" shadow_threshold "${shadow_contents}")
        if(shadow_threshold STREQUAL "")
            message(FATAL_ERROR "Shadow threshold missing: ${shadow_title}")
        endif()
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/${shadow_title}ShadowOrientation.inc" "${shadow_body}\n")
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/${shadow_title}ShadowThreshold.inc" "${shadow_threshold}\n")
        file(SHA256 "${shadow_source}" shadow_source_hash)
        string(SHA256 shadow_body_hash "${shadow_body}")
        file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/ShadowOrientationSourceProof.txt"
            "${shadow_title}_source_sha256=${shadow_source_hash}\n${shadow_title}_orientation_sha256=${shadow_body_hash}\n")
    endforeach()
    add_executable(core_shadow_orientation_cache_tests ShadowOrientationCacheTest.cpp)
    target_include_directories(core_shadow_orientation_cache_tests PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}
        ${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas
        ${CMAKE_SOURCE_DIR}/Core/Libraries/Include
        ${CMAKE_SOURCE_DIR}/Dependencies/Utility)
    target_link_libraries(core_shadow_orientation_cache_tests PRIVATE
        core_wwmath core_wwstub core_wwdebug core_wwlib winmm)
    if(IS_VS6_BUILD)
        target_link_libraries(core_shadow_orientation_cache_tests PRIVATE stlport)
    endif()
    set_target_properties(core_shadow_orientation_cache_tests PROPERTIES
        CXX_STANDARD 98 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    add_test(NAME core_shadow_orientation_cache_tests COMMAND core_shadow_orientation_cache_tests)
    set_tests_properties(core_shadow_orientation_cache_tests PROPERTIES TIMEOUT 30)

    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/RawAnimationFrameSourceProof.txt" "")
    foreach(raw_title Generals GeneralsMD)
        set(raw_source "${CMAKE_SOURCE_DIR}/${raw_title}/Code/Libraries/Source/WWVegas/WW3D2/hrawanim.cpp")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${raw_source}")
        file(READ "${raw_source}" raw_contents)
        string(REPLACE "\r\n" "\n" raw_contents "${raw_contents}")
        file(SHA256 "${raw_source}" raw_source_hash)
        file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/RawAnimationFrameSourceProof.txt"
            "${raw_title}_source_sha256=${raw_source_hash}\n")
        foreach(raw_method Get_Translation Get_Orientation Get_Transform)
            string(FIND "${raw_contents}" "void HRawAnimClass::${raw_method}(" raw_start)
            if(raw_start LESS 0)
                message(FATAL_ERROR "Raw animation method missing: ${raw_title}/${raw_method}")
            endif()
            string(SUBSTRING "${raw_contents}" ${raw_start} -1 raw_body)
            string(FIND "${raw_body}" "\n}" raw_end)
            if(raw_end LESS 0)
                message(FATAL_ERROR "Raw animation method end missing: ${raw_title}/${raw_method}")
            endif()
            string(SUBSTRING "${raw_body}" 0 ${raw_end} raw_body)
            string(REGEX MATCHALL "rts::animation::SelectRawAnimationFrame0\\(frame\\)" raw_calls "${raw_body}")
            list(LENGTH raw_calls raw_call_count)
            if(NOT raw_call_count EQUAL 1 OR raw_body MATCHES "Float_To_Long")
                message(FATAL_ERROR "Raw interval selector disconnected: ${raw_title}/${raw_method}")
            endif()
            string(SHA256 raw_body_hash "${raw_body}")
            file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/RawAnimationFrameSourceProof.txt"
                "${raw_title}_${raw_method}_sha256=${raw_body_hash}\n")
        endforeach()
    endforeach()
    add_executable(core_raw_animation_frame_tests RawAnimationFrameTest.cpp)
    target_include_directories(core_raw_animation_frame_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas
        ${CMAKE_SOURCE_DIR}/Core/Libraries/Include
        ${CMAKE_SOURCE_DIR}/Dependencies/Utility)
    target_link_libraries(core_raw_animation_frame_tests PRIVATE
        core_wwmath
        core_wwstub
        core_wwdebug
        core_wwlib
        winmm)
    if(IS_VS6_BUILD)
        target_link_libraries(core_raw_animation_frame_tests PRIVATE stlport)
    endif()
    set_target_properties(core_raw_animation_frame_tests PROPERTIES
        CXX_STANDARD 98 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    add_test(NAME core_raw_animation_frame_tests COMMAND core_raw_animation_frame_tests)
    set_tests_properties(core_raw_animation_frame_tests PROPERTIES TIMEOUT 30)
endif()

include(${CMAKE_CURRENT_LIST_DIR}/ShadowSecondPassUploadReuseTest.cmake)
