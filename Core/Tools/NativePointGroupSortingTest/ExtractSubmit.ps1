param([Parameter(Mandatory=$true)][string]$SourceRoot,
      [Parameter(Mandatory=$true)][string]$OutputRoot)
$ErrorActionPreference = 'Stop'
$path = Join-Path $SourceRoot 'Core/Libraries/Source/WWVegas/WW3D2/pointgr.cpp'
$text = [IO.File]::ReadAllText($path).Replace("`r`n", "`n")
# Extract balanced production functions, ignoring comments and quoted literals.
function Get-Method([string]$pattern) {
    $matches = [regex]::Matches($text, $pattern, [Text.RegularExpressions.RegexOptions]::Multiline)
    if ($matches.Count -ne 1) { throw "Expected one function $pattern, got $($matches.Count)" }
    $start = $matches[0].Index
    $depth = 0; $opened = $false; $mode = 'code'
    for ($i = $start; $i -lt $text.Length; ++$i) {
        $c = $text[$i]; $next = if ($i + 1 -lt $text.Length) { $text[$i+1] } else { [char]0 }
        if ($mode -eq 'line') { if ($c -eq "`n") { $mode = 'code' }; continue }
        if ($mode -eq 'block') { if ($c -eq '*' -and $next -eq '/') { $mode = 'code'; ++$i }; continue }
        if ($mode -eq 'string' -or $mode -eq 'char') {
            if ($c -eq '\') { ++$i; continue }
            if (($mode -eq 'string' -and $c -eq '"') -or ($mode -eq 'char' -and $c -eq "'")) { $mode = 'code' }
            continue
        }
        if ($c -eq '/' -and $next -eq '/') { $mode = 'line'; ++$i; continue }
        if ($c -eq '/' -and $next -eq '*') { $mode = 'block'; ++$i; continue }
        if ($c -eq '"') { $mode = 'string'; continue }
        if ($c -eq "'") { $mode = 'char'; continue }
        if ($c -eq '{') { ++$depth; $opened = $true }
        if ($c -eq '}') {
            if (!$opened) { throw "Unexpected closing brace in $pattern" }
            --$depth
            if ($depth -eq 0) { return $text.Substring($start, $i - $start + 1) + "`n" }
        }
    }
    throw "Truncated function $pattern"
}
function Require([string]$body, [string]$pattern, [string]$name) {
    if ([regex]::Matches($body, $pattern, [Text.RegularExpressions.RegexOptions]::Singleline).Count -ne 1) {
        throw "Missing or ambiguous $name"
    }
}
$helper = (Get-Method '^struct PackedQuadCommand\s*\{') + ";`n"
$helper += Get-Method '^static bool Submit_Native_Sorted_Quads\('
$helper += Get-Method '^static inline unsigned int Pack_Particle_Color\('
$helper += "#if defined(_M_X64) || defined(__x86_64__)`n"
$helper += Get-Method '^static bool Read_Packed_Quad_View\('
$helper += "#endif`n"
$helper += Get-Method '^template<bool direct = false, bool contiguous = false, bool standard = false, class Offset = Vector4, class TexCoord = Vector2>\s*static void Pack_Particle_Quad_Vertices\('
$helper += "#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)`n"
$helper += Get-Method '^static bool Standard_Particle_UV\('
$helper += Get-Method '^bool rts::point::AheadPage::build\('
$helper += "#endif`n"
$resume = Get-Method '^static bool Matches_Sorted_Billboard_State\('
$resume += Get-Method '^static unsigned long long Active_Particle_Frame\('
$pointText = $text
$text = [IO.File]::ReadAllText((Join-Path $SourceRoot 'Core/Libraries/Source/WWVegas/WW3D2/pointgr.h'))
$resume += (Get-Method '^struct ParticlePublicationLane\s*\{') + ";`n"
$text = $pointText
$resume += Get-Method '^static bool Valid_Particle_Material\('
$resume += Get-Method '^bool ParticlePublicationLane::CanHintSampler\('
$resume += Get-Method '^bool ParticlePublicationLane::ReuseMaterial\('
$resume += Get-Method '^bool ParticlePublicationLane::ReuseShader\('
$resume += Get-Method '^void ParticlePublicationLane::PublishShader\('
$resume += Get-Method '^static bool Resume_After_Streak\('
$text = [IO.File]::ReadAllText((Join-Path $SourceRoot 'Core/Libraries/Source/WWVegas/WW3D2/nativew3dgameclientcommands.cpp')).Replace("`r`n", "`n")
$failure = Get-Method '^void RecordGameRenderFailure\('
$failure += Get-Method '^void DrawGameSortedTriangles\(const GameBoundingSphere &'
$emitter = Get-Method '^bool AcquireTextureHandle\('
$emitter += Get-Method '^template<bool pinned>\s*static void ApplyGameTexture\('
$emitter += Get-Method '^void SetGameTexturePinned\('
$emitter += Get-Method '^static NativeW3D2 \*EmitterOwner\('
$emitter += Get-Method '^static bool EmitterCommandResult\('
$emitter += Get-Method '^void SetGameEmitterTransform\('
$emitter += Get-Method '^template<bool packed>\s*static bool BindEmitterIndex\('
$emitter += Get-Method '^template<bool packed>\s*static bool BindEmitterBuffers\('
$emitter += Get-Method '^bool SetPackedEmitterBuffers\('
$emitter += Get-Method '^bool SetGameEmitterBuffers\('
$emitter += Get-Method '^void DrawGameEmitterStreak\('
Require $text 'bool IsEmitterBatchEnabled\(\).*?rts::performance::Option\("RTS_EMITTER_BATCH"\);\s*return value && value\[0\] == ''1'' && !value\[1\];' 'exact switch for typed emitter calls'
$text = [IO.File]::ReadAllText((Join-Path $SourceRoot 'Core/Libraries/Source/WWVegas/WW3D2/streakRender.cpp'))
Require $text 'const bool emitterBatch = rts::render::IsEmitterBatchEnabled\(\).*?ordinaryTexture\(\);.*?SetGameMaterial\(mat\);.*?writePin\.emplace\(\);.*?CanPackSortedStreak\(vnum, triangleIndex \* 3\).*?DynamicVBAccessClass Verts.*?rts::quad::PackStreak\(.*?Lock.Commit\(\).*?DynamicIBAccessClass ib_access.*?lock.Commit\(\).*?writePin.reset\(\);\s*const bool typed = emitterBatch && sorting && ordinaryTexture\(\);.*?if \(typed && packedBuffers\)\s*bound = rts::render::SetPackedEmitterBuffers\(ib_access, Verts\);.*?if \(typed\)\s*bound = rts::render::SetGameEmitterBuffers\(ib_access, Verts\);.*?if \(!bound\).*?return;.*?if \(typed && ordinaryTexture\(\)\).*?SetGameTexturePinned\(pin, 0, Texture\);.*?SetGameShader\(shader\);.*?if \(typed\)\s*rts::render::DrawGameEmitterStreak\(ToGameBoundingSphere\(obj_sphere\), triangleIndex, vnum\);' 'streak buffers, material, live texture, shader and sphere order'
Require $text 'materialReused = publication->ReuseMaterial\(pin.Get\(\), mat\);.*?if \(!materialReused\).*?SetGameMaterial\(mat\);.*?SetGameEmitterBuffers\(ib_access, Verts\);.*?SetGameTexturePinned\(pin, 0, Texture\);.*?publication->ReuseShader\(pin.Get\(\), shader.Get_Bits\(\),.*?if \(shaderReused\) \{\s*\+\+publication->streakShaderHits;\s*\} else \{\s*rts::render::SetGameShader\(shader\);\s*publication->PublishShader\(pin.Get\(\), shader.Get_Bits\(\)\);' 'streak revision checked after live texture, issued shader seeds proof'
$text = $pointText
$billboardRun = Get-Method '^static bool Can_Render_Billboard_Run\('
$compact = Get-Method '^bool PointGroupClass::Try_Render_Particle_Emitter\('
$normal = Get-Method '^void PointGroupClass::Render_Internal\('
Require $normal 'command\.warm = compact;.*?Read_Packed_Quad_View\(.*?if \(snapshotView && !finiteSnapshot\) \{.*?command\.continuation = nullptr;.*?for \(float value : capturedView\.values\).*?if \(!snapshotView\)\s*\{.*?command\.continuation = nullptr;.*?billboardOwner\.reset\(\);.*?command\.tryShader\(.*?if \(command\.warm\)\s*Texture->Bind_Repeated_Billboard\(\*billboardOwner, &command\.continuation\);.*?rts::quad::NearestMode\(\).*?reservation\.Commit\(\);.*?command\.submit\(committed,.*?command\.continuation = nullptr;.*?DynamicVBAccessClass PointVerts' 'warm admissions stop before scalar exceptions, owner release and pool growth'
$particle = Get-Method '^void PointGroupClass::Render_Particle_Batch\('
$pack = Get-Method '^bool PointGroupClass::Pack_Billboard_Quad_Chunk\('
Require $particle 'if \(PointLoc == locations && PointDiffuse == colors && PointSize == sizes &&\s*PointOrientation == orientations && !APT && !PointFrame && count >= 0\) \{\s*PointCount = count;\s*VPXMin = VPYMin = VPXMax = VPYMax = 0\.0f;\s*\} else \{\s*Set_Arrays\(locations, colors, nullptr, sizes, orientations, nullptr, count\);' 'particle shared buffer and range state'
Require $normal 'if \(!particleBatch && APT\).*?else if \(!particleBatch\).*?const bool fused_billboards = particleBatch \|\| Can_Pack_Billboard_Quads\(.*?GetGameTransformChecked\(' 'specialized input before the shared camera command'
Require $normal 'const float \*streamView = nullptr;\s*#if defined\(_WIN64\)\s*if \(particleBatch && snapshotView && sort && \(compact \|\| \(run && run->stream\)\) &&\s*PointMode == QUADS && vnum <= MAX_VB_SIZE\)\s*streamView = capturedView.values;.*?if \(fused_billboards\) \{\s*if \(!Pack_Billboard_Quad_Chunk\(vb, fvfinfo, view, current, delta, particleBatch && sort, streamView\)\)' 'only pinned single-chunk particle batches select stream packing'
Require $pack 'if \(!Can_Pack_Billboard_Quads\(.*?return false;.*?const bool packed = .*?if \(particleBatch && packed && diffuse\) \{\s*const int start = first_vertex / 4;\s*Pack_Particle_Quad_Vertices\(vertices,\s*vertex_count / 4, view, locations \+ start, diffuse \+ start, sizes \+ start,\s*orientations \+ start, packedParticleOffsets, uv, streamView\);\s*return true;' 'validated live layout and correct chunk source offset'
Require $text '_QuadVertexLocationOrientationTable\[i\]\[j\]\.Z = quad_locs\[j\]\.Z;\s*#if defined\(_WIN64\)\s*const Vector3 &offset = _QuadVertexLocationOrientationTable\[i\]\[j\];\s*packedParticleOffsets\[i\]\[j\] = Vector4\(offset.X, offset.Y, offset.Z, 0.0f\);' 'all packed offsets sourced from the original orientation table'
Require $text 'bool PointGroupClass::_Init\(\).*?standardParticleUV = false;.*?standardParticleUV = Standard_Particle_UV\(_QuadVertexUVFrameTable\[0\]\);\s*pointTablesReady = true;.*?void PointGroupClass::_Shutdown\(\).*?standardParticleUV = false;.*?delete \[\] _QuadVertexUVFrameTable' 'verify exact UV at initialization and invalidate before release'
Require $normal 'Texture->Bind_Repeated_Billboard\(\*billboardOwner\).*?if \(streamView && \(compact \|\| run->directBillboards\) && delta % 4 == 0 && PointCount == delta / 4 &&\s*PointDiffuse && PointDiffuse->Get_Array\(\) &&\s*Can_Pack_Billboard_Quads\(.*?rts::quad::NearestMode\(\)\).*?DynamicVBAccessClass::BillboardStream reservation\(delta\);\s*if \(auto \*out = reservation.Data\(\)\).*?const bool prepared = !compact && run->ahead && run->ahead->copy\(out, PointCount,\s*streamView, Particle_Table_Generation\(\), PointLoc->Get_Array\(\),\s*PointDiffuse->Get_Array\(\), PointSize->Get_Array\(\), PointOrientation->Get_Array\(\)\);\s*if \(!prepared && \(compact \|\| run->pointStream\)\) \{\s*const auto writeQuads = \[&\] \{\s*Pack_Particle_Quad_Vertices<true, true>\(.*?packedParticleOffsets, _QuadVertexUVFrameTable\[0\], streamView\);\s*\};\s*if \(!compact && run->held && !run->billboardRun\)\s*run->held->pack\(out, PointCount, streamView, Particle_Table_Generation\(\),\s*PointLoc->Get_Array\(\), PointDiffuse->Get_Array\(\), PointSize->Get_Array\(\),\s*PointOrientation->Get_Array\(\), writeQuads\);\s*else if \(\(compact \|\| run->microQuads\) && standardParticleUV\) \{.*?const auto writeStandard = \[&\] \{\s*Pack_Particle_Quad_Vertices<true, true, true>\(.*?PointCount, view, PointLoc->Get_Array\(\), PointDiffuse->Get_Array\(\),\s*PointSize->Get_Array\(\), PointOrientation->Get_Array\(\),\s*packedParticleOffsets, _QuadVertexUVFrameTable\[0\], streamView\);\s*\};\s*if \(compact && run->held\)\s*run->held->pack\(out, PointCount, streamView, Particle_Table_Generation\(\),\s*PointLoc->Get_Array\(\), PointDiffuse->Get_Array\(\), PointSize->Get_Array\(\),\s*PointOrientation->Get_Array\(\), writeStandard\);\s*else writeStandard\(\);.*?\}\s*else writeQuads\(\);.*?\} else if \(!prepared\)\s*Pack_Particle_Quad_Vertices<true>\(.*?packedParticleOffsets, _QuadVertexUVFrameTable\[0\], streamView\);\s*reservation.Commit\(\);\s*if \(!rendererActive\(\)\) \{\s*rts::render::RecordGameRenderFailure\(rts::render::RENDER_RESULT_FAILED\);\s*break;\s*\}\s*const auto \*committed = reservation.Committed_Data\(\);\s*std::optional<rts::point::KeyScope> keys;\s*if \(prepared && committed && run->ahead->page->keysEnabled\)\s*keys.emplace\(committed, run->ahead->packed\(\), run->ahead->count,\s*run->ahead->depths\(\), run->ahead->page->fp\);\s*#ifdef RTS_TYPED_POINT_OWNER.*?if \(compact && command.native && command.native == billboardOwner->Get\(\)\) \{\s*if \(!command.submit\(committed, static_cast<unsigned>\(delta\),\s*SortingQuads \? SortingQuads->Get_Index_Data\(\) : nullptr,\s*SortingQuads \? SortingQuads->Get_Initialized_Index_Count\(\) : 0U\)\)\s*break;.*?\} else\s*#endif\s*if \(!Submit_Native_Sorted_Quads\(committed,.*?&capturedView, &\*billboardOwner, true, &command\)\)\s*break;.*?\+\+run->streamAccepted;\s*current \+= delta;\s*if constexpr \(compact\) break;\s*continue;\s*\}\s*\}\s*#endif.*?if \(deferredView\) \{\s*rts::quad::UnpackView\(capturedView.values, view\);\s*deferredView = false;\s*\}\s*#endif\s*DynamicVBAccessClass PointVerts' 'typed reservation after Apply, check ownership after readiness, fallback only on miss'
Require $normal 'PackedQuadCommand command;\s*auto &capturedView = command.packet.billboardView;.*?bool deferredView = compact \|\| \(particleBatch && run && run->quadPack && billboardOwner\);.*?if \(!Read_Packed_Quad_View\(\*billboardOwner, capturedView,\s*compact \|\| \(run->directBillboards && run->pointStream\) \? &command : nullptr\)\).*?run->ready = false;\s*return;.*?else\s*#endif\s*if \(!rts::render::GetGameTransformChecked\(.*?finiteSnapshot = snapshotView && deferredView && rts::quad::FiniteView\(capturedView.values\);.*?if \(snapshotView && !finiteSnapshot\).*?if \(deferredView\) rts::quad::UnpackView\(capturedView.values, view\);.*?SetGameTransform\(rts::render::GAME_TRANSFORM_VIEW, view\);' 'single camera admission and late restore from original capture'
$volume = Get-Method '^void PointGroupClass::RenderVolumeParticle\('
# These checks bind both actual call sites to the same committed exact-size
# helper, while the executable exercises the extracted helper and real sorter.
$gate = '(?s)#if defined\(_WIN64\)\s*if \(sort && PointMode == QUADS && rts::render::IsNativeGameRendererActive\(\)\)\s*\{\s*if \(!Submit_Native_Sorted_Quads\(PointVerts.Get_Sorted_Vertex_Data\(\),\s*static_cast<unsigned int>\(delta\),\s*PointVerts.FVF_Info\(\).Get_FVF_Size\(\),\s*PointVerts.FVF_Info\(\).Get_FVF\(\),\s*SortingQuads \? SortingQuads->Get_Index_Data\(\) : nullptr,\s*SortingQuads \? SortingQuads->Get_Initialized_Index_Count\(\) : 0U\)\)\s*\{\s*break;\s*\}\s*current \+= delta;\s*continue;\s*\}\s*#endif'
foreach ($pair in @(@('normal',$normal), @('volume',$volume))) {
    $name = $pair[0]; $body = $pair[1]
    $expectedGate = $gate
    if ($name -eq 'normal') {
        $expectedGate = $gate.Replace('rts::render::IsNativeGameRendererActive', 'rendererActive').Replace(
            '0U\)\)', '0U,\s*snapshotView \? &capturedView : nullptr,\s*snapshotView \? &\*billboardOwner : nullptr, streamView != nullptr\)\)').Replace(
            'current \+= delta;', 'if \(streamView\) \+\+run->streamAccepted;\s*current \+= delta;').Replace(
            '\s*#endif', '\s*if \(snapshotView\) \{\s*(?://[^\n]*\s*)*rts::render::RecordGameRenderFailure\(rts::render::RENDER_RESULT_FAILED\);\s*break;\s*\}\s*#endif')
        Require $body 'const bool interrupted = !compact && particleBatch && run && run->afterStreak && !run->ready;\s*if \(run\) run->afterStreak = false;.*?const unsigned long long resumeFrame = interrupted && billboardOwner \?\s*Active_Particle_Frame\(billboardOwner->Get\(\)\) : 0;\s*if \(interrupted && !resumeFrame\) billboardOwner.reset\(\);.*?GetGameTransformChecked\(.*?if \(interrupted && runEligible && billboardOwner\)\s*resumed = Resume_After_Streak\(\*run, billboardOwner->Get\(\), PointMaterial, Texture, capturedView, resumeFrame\);' 'one-shot streak guard and frame validation across GET_VIEW'
        Require $body 'GetGameTransformChecked\(.*?bool changeShader = checkRun && \(resumed \|\| run->pipeline\.ShaderBits\(\) != Shader.Get_Bits\(\)\);.*?if \(resumed && run->lane && run->lane->ReuseShader\(billboardOwner->Get\(\), Shader.Get_Bits\(\),\s*PointMaterial->Get_Renderer_Material_State\(\)\)\) \{\s*changeShader = false;\s*\+\+run->lane->pointShaderHits;\s*\}.*?bool snapshotView = resumed \|\| \(checkRun && billboardOwner && billboardOwner->Get\(\) &&\s*Matches_Sorted_Billboard_State\(\*run, PointMaterial\)\);.*?if \(!snapshotView\)\s*#endif\s*rts::render::SetGameTransform\(rts::render::GAME_TRANSFORM_VIEW, identity\)' 'pinned repeat and transition guard'
        Require $body 'GetGameTransformChecked\(.*?billboardOwner \? &\*billboardOwner : nullptr\).*?const auto rendererActive = .*?if \(!billboardOwner\)\s*return rts::render::IsNativeGameRendererActive\(\);\s*return command.ready\(\*billboardOwner\);.*?WW3D::Is_Sorting_Enabled\(\) && rendererActive\(\);.*?if \(preparedRun && sort && current == vnum && rendererActive\(\)\)' 'live readiness at each pinned boundary'
        Require $body 'for \(float value : capturedView.values\).*?if \(changeShader\) \{.*?snapshotView = false;\s*break;\s*\}.*?RecordGameRenderFailure\(rts::render::RENDER_RESULT_INVALID_ARGUMENT\)' 'nonfinite transition restore fallback'
        Require $body 'Texture->Is_Initialized\(\) && !Texture->Is_Procedural\(\) &&\s*typeid\(\*Texture\) == typeid\(TextureClass\)\)\s*billboardOwner.emplace\(\);' 'exact texture guard'
        Require $body 'GAME_TRANSFORM_VIEW, identity\);.*?if \(!snapshotView && changeShader && Texture && Texture->Is_Initialized\(\) &&\s*!Texture->Is_Procedural\(\) && typeid\(\*Texture\) == typeid\(TextureClass\)\)\s*allowTransition = true;.*?checkRun && \(!changeShader \|\| allowTransition\) &&\s*Matches_Sorted_Billboard_State\(\*run, PointMaterial\)' 'transition revalidation after view publication'
        Require $body 'if \(reuse\) \{\s*if \(changeShader\) \{\s*#ifdef RTS_TYPED_POINT_OWNER\s*if \(snapshotView && run->pointShader && command.tryShader\(\*billboardOwner, Shader\)\) \{\s*if \(run->billboardCounters\) \+\+run->billboardCounters->pinnedShaderAttempts;\s*\} else\s*#endif\s*rts::render::SetGameShader\(Shader\);.*?if \(snapshotView && run->lane\)\s*run->lane->PublishShader\(billboardOwner->Get\(\), Shader.Get_Bits\(\)\);.*?if \(changeShader && rts::render::HasLegacyStatePublicationFailure\(\)\) \{\s*if \(snapshotView\) \{\s*snapshotView = false;\s*billboardOwner.reset\(\);\s*rts::render::SetGameTransform\(rts::render::GAME_TRANSFORM_VIEW, identity\);\s*\}\s*rts::render::SetGameTexture\(0, Texture\);\s*\} else if \(snapshotView && run->emitterBatch\) \{.*?Texture->Bind_Repeated_Billboard\(\*billboardOwner\);\s*\} else\s*Texture->Bind_Repeated_Billboard\(\);' 'shader transition and texture failure fallback'
        Require $body 'if \(snapshotView\) \{\s*if \(rts::render::MatchesTrackedBillboardView\(capturedView\)\)\s*return;.*?run->ready = false;.*?SetGameTransform\(rts::render::GAME_TRANSFORM_VIEW, view\)' 'conditional view restore'
    }
    Require $body $expectedGate "$name native quad gate/capture"
    Require $body 'delta\s*=\s*MIN\(vnum-current,MAX_VB_SIZE\)' "$name chunk ceiling"
    Require $body '(?s)Lock\.Commit\(\).*?Submit_Native_Sorted_Quads.*?SetGameIndexBuffer.*?DrawGameSortedTriangles.*?DrawGameTriangles' "$name commit and legacy fallback order"
}
Require $normal 'const bool sort = Billboard\s*&&.*?Shader.Get_Dst_Blend_Func\(\).*?Shader.Get_Alpha_Test\(\).*?WW3D::Is_Sorting_Enabled\(\)' 'normal sort policy'
Require $volume 'const bool sort = \(Shader.Get_Dst_Blend_Func\(\).*?Shader.Get_Alpha_Test\(\).*?WW3D::Is_Sorting_Enabled\(\)' 'volume sort policy'
$text = [IO.File]::ReadAllText((Join-Path $SourceRoot 'Core/GameEngineDevice/Source/W3DDevice/GameClient/W3DParticleSys.cpp'))
Require $text 'static const bool lanes = particleOptionEnabled\("RTS_PARTICLE_LANES"\);.*?if \(lanes && emitterBatch\)\s*sortedRun.lane = &lane;.*?if \(sortedRun.lane\)\s*m_streakLine->Render_Particle_Line\(rinfo, sortedRun.lane\);' 'native lane admission and manager-local lifetime'
Require $text 'static const bool direct = particleOptionEnabled\("RTS_BILLBOARD_STREAM"\);\s*if \(direct && stream && emitterBatch && rts::render::ParticleSlotsEnabled\(\) && rts::UseParallelPipelines\(\)\)\s*\{\s*sortedRun.directBillboards = true;' 'native parallel billboard admission'
Require $text 'static const bool quadPack = particleOptionEnabled\("RTS_QUAD_PACK"\);\s*if \(quadPack && stream && emitterBatch && rts::render::ParticleSlotsEnabled\(\) && rts::UseParallelPipelines\(\)\)\s*\{\s*sortedRun.quadPack = lane.quadPack = true;' 'native quad pack admission'
Require $text 'IsOne\(std::getenv\("RTS_POINT_AHEAD"\)\).*?particleOptionEnabled\("RTS_BILLBOARD_STREAM"\).*?enablePointIndex\(PointAhead::Page::MaxRanges\)' 'explicit worker and warm stream admission'
Require $text 'if \(m_pointAhead\) m_pointAhead->queue\(m_renderPage\);.*?const auto packed = m_pointAhead \? m_pointAhead->take\(m_renderPage\).*?pointBatch.phase = pointPhase;.*?sortedRun.ahead = &pointBatch;' 'stack-pinned geometry and current phase'
Require $text 'const unsigned packedFirst = sortedRun.ahead && tickInputs && !prepared &&\s*static_cast<unsigned>\(count\) == particleCount &&.*?packed->epoch == m_renderPage.epoch\(\).*?packed->find\(m_renderPage.offsetOf\(tickInputs\), particleCount\).*?if \(pendingSorted && sortedRun.ahead\) pointBatch.append\(packedFirst, count\);.*?if \(sortedBillboard && sortedRun.ahead\) pointBatch.start\(packedFirst, count\);' 'only complete live spans enter a contiguous emitter run'
Require $text 'UseNativeDefaults\(\) && rts::performance::IsOne\(std::getenv\("RTS_EFFECT_HOLD"\)\).*?m_effectHold = NEW rts::point::EffectHold.*?m_effectHold->reset\(\);.*?m_effectHold->interrupt\(\);.*?heldBatch.begin\(\*m_effectHold, m_renderPage, particleBounds\).*?sortedRun.held = &heldBatch;' 'explicit owner-local hold and traversal invalidation'
Require $text 'tickInputs = sys->renderInputs\(m_renderPage\);.*?if \(!prepared && tickInputs\).*?heldBatch.compact\(streamView, tickInputs, particleCount, points.capacity,.*?heldFirst,\s*isStreak \? personalities : nullptr\).*?const auto probePointTexture = .*?if \(probed\) texture = probePointTexture\(textureName\);.*?if \(pendingSorted && sortedRun.held\) heldBatch.append\(heldFirst, count\);.*?if \(sortedBillboard && sortedRun.held\) heldBatch.start\(heldFirst, count\);' 'held ranges require current live spans and follow the accepted batch'
$guard = Get-Method '^static bool particleOptionEnabled\('
$guard += Get-Method '^static bool effectBatchEnabled\('
Require $text 'static const bool effectBatch = effectBatchEnabled\(\) && effectStream && pointStream;' 'batch lookup needs both native effect and point streams'
# The modeled owner excludes the D3D11 branch. Check its production switch
# alongside the extracted producer guard so their title defaults cannot drift.
$ownerText = [IO.File]::ReadAllText((Join-Path $SourceRoot 'Core/Libraries/Source/WWVegas/WW3D2/nativew3d2.cpp'))
Require $ownerText ('static const bool effectBatch = rts::performance::UseNativeDefaults\(\) &&\s*' +
    'rts::performance::IsOne\(rts::performance::Option\("RTS_EFFECT_BATCH"\)\);.*?' +
    'if \(effectBatch && billboard && billboard->direct && billboard->pinned && snapshotView &&') 'title-gated fixed batch for pinned billboard draws'
$guard += Get-Method '^static bool billboardRunEnabled\('
Require $text ('static const bool billboardRun = billboardRunEnabled\(\);\s*' +
    'if \(billboardRun && effectStream && sortedRun.directBillboards &&\s*' +
    'sortedRun.pointStream && sortedRun.quadPack && !sortedRun.ahead && !sortedRun.held\)\s*\{\s*' +
    'static const bool pinnedShader = particleOptionEnabled\("RTS_POINT_SHADER"\);\s*' +
    'sortedRun.billboardRun = sortedRun.compactEmitters = true;\s*sortedRun.pointShader = pinnedShader;\s*\}') 'synchronous billboard run with independent shader opt-out'
$guard += Get-Method '^static bool compactEmittersEnabled\('
$guard += "#ifdef RTS_TYPED_POINT_OWNER`n" + $billboardRun + $particle + "#endif`n"
$guard += $compact
Require $text 'static const bool compactEmitters = compactEmittersEnabled\(\);\s*sortedRun.compactEmitters = compactEmitters && effectStream && sortedRun.directBillboards &&\s*sortedRun.pointStream && sortedRun.quadPack && !sortedRun.ahead && !sortedRun.held;' 'compact emitters require synchronous native streams'
Require $text 'if \(sortedBillboard && sortedRun.compactEmitters && sortedRun.ready &&\s*!sortedRun.afterStreak && !hasMatchingNext\(\) &&\s*m_pointGroup->Try_Render_Particle_Emitter\(rinfo, sortedRun,\s*\{texture, shader, m_posBuffer, m_RGBABuffer, m_sizeBuffer, m_angleBuffer, count\}\)\)\s*\{\s*\+\+m_sortedBatches;\s*if \(renderSerial != m_resetSerial\) return;\s*m_onScreenParticleCount \+= count;\s*continue;\s*\}\s*#endif\s*m_pointGroup->Set_Particle_Quads' 'consume one warm binding before ordinary setup and preserve reset guard'
$guard += Get-Method '^static bool microQuadsEnabled\('
$guard += Get-Method '^static bool heldRunEnabled\('
Require $text 'const bool heldRun = !hold && heldRunEnabled\(\);\s*if \(\(hold \|\| heldRun\).*?m_effectHold = NEW rts::point::EffectHold\(dir && \*dir, heldRun\);.*?if \(m_effectHold && !m_effectHold->runsOnly && effectStream.*?sortedRun.held = &heldBatch;.*?sortedRun.pointShader = pinnedShader;.*?if \(m_effectHold && m_effectHold->runsOnly && sortedRun.billboardRun &&\s*!sortedRun.microQuads && !sortedRun.directDispatch &&\s*heldBatch.begin\(\*m_effectHold, m_renderPage, particleBounds\)\)\s*sortedRun.held = &heldBatch;' 'legacy hold wins and the run pilot follows synchronous run selection'
Require $text 'const bool heldSpan = sortedRun.held &&\s*\(!sortedRun.billboardRun \|\| \(billboard && !canBatch && !isStreak && !isVolume\)\);.*?heldSpan \? heldBatch.compact\(' 'run cache excludes immediate, streak and volume spans'
$guard += Get-Method '^static bool pointShaderEnabled\('
Require $text 'sortedRun.quadPack = lane.quadPack = true;\s*static const bool pointShader = pointShaderEnabled\(\);\s*sortedRun.pointShader = pointShader && sortedRun.directBillboards && sortedRun.pointStream;' 'pinned shader requires native packed point stream'
Require $text 'static const bool microQuads = microQuadsEnabled\(\);\s*sortedRun.microQuads = microQuads && effectStream && sortedRun.directBillboards &&\s*sortedRun.pointStream && sortedRun.quadPack && !sortedRun.ahead && !sortedRun.held;' 'opt-in micro quads only on native synchronous streams'
Require $text 'const bool micro = sortedRun.microQuads && billboard && !isStreak && !isVolume;.*?micro \? streamView.compactBillboards\(tickInputs, particleCount, points.capacity,\s*points.positions, points.sizes, points.colors, points.angles\) :\s*effectStream \? streamView.compact\(tickInputs, particleCount, points.capacity,' 'live complete arrays and fallback before callbacks'
$guard += Get-Method '^static bool canCombineParticleEmitters\('
Require $text 'return rts::performance::IsOne\(rts::performance::Option\(name\)\);.*?static const bool stream = particleOptionEnabled\("RTS_PARTICLE_STREAM"\);\s*static const bool emitterBatch = rts::render::IsEmitterBatchEnabled\(\);\s*static const bool fastPath = emitterBatch \|\| stream \|\| particleOptionEnabled\("RTS_PARTICLE_FAST_PATH"\);.*?sortedRun.stream = stream;\s*sortedRun.emitterBatch = emitterBatch;.*?if \(!sortedBillboard\)\s*\{\s*sortedRun.ready = false;\s*sortedRun.afterStreak = false;.*?m_streakLine->Render\( rinfo \);.*?sortedRun.afterStreak = fastPath;' 'configured resume after a streak only'
Require $text 'const auto renderSortedBatch = .*?m_pointGroup->Render_Particle_Batch\(rinfo, sortedRun, m_posBuffer, m_RGBABuffer,\s*m_sizeBuffer, m_angleBuffer, count\);.*?if \(pendingSorted\)\s*renderSortedBatch\(pendingPointCount\);.*?if \(sortedBillboard\)\s*\{\s*renderSortedBatch\(count\);\s*if \(renderSerial != m_resetSerial\) return;\s*m_onScreenParticleCount \+= count;\s*continue;' 'whole sorted batches, pending and single'
Require $text 'if \(pendingPointCount == MAX_POINTS_PER_GROUP \|\| \(pendingSorted && !hasMatchingNext\(\)\)\)\s*\{\s*flushPointBatch\(\);\s*if \(renderSerial != m_resetSerial\) return;\s*\}\s*m_onScreenParticleCount \+= count;' 'abandon flushed batch on manager reset'
$guard += (Get-Method '^struct ParticlePointArrays\s*\{') + ";`n"
Require $text 'const bool defer = count < MAX_POINTS_PER_GROUP &&\s*\(canBatch \|\| \(sortedBillboard && hasMatchingNext\(\)\)\) &&\s*canCombineParticleEmitters\(texture\) && it.stillCurrent\(\);.*?pendingTextureName = textureName;' 'only defer a live emitter after material admission'
Require $text 'AsciiString pendingTextureName;.*?sameName\(pendingTextureName, textureName\);.*?else if \(pendingPointCount != 0\).*?flushPointBatch\(\);.*?if \(!it.stillCurrent\(\)\) continue;.*?const unsigned particleCount = sys->getParticleCount\(\);' 'own the deferred name and guard pre-capture callback deletion'
Require $text 'const UnsignedInt capturedDepth = isVolume \? sys->getVolumeParticleDepth\(\) : 0;.*?const UnsignedInt volumeParticleDepth = isVolume && it.stillCurrent\(\) \?\s*sys->getVolumeParticleDepth\(\) : capturedDepth;' 'removed volume keeps its captured depth'
Require $text 'm_streakLine->Set_Texture\( texture \);\s*if \(texture\) texture->Release_Ref\(\);.*?m_pointGroup->Set_Particle_Quads\(texture, shader, billboard\);.*?if \(texture\) texture->Release_Ref\(\);' 'empty name has no lookup reference to release'
Require $text 'static const bool pointStream = particleOptionEnabled\("RTS_POINT_STREAM"\) &&\s*stream && emitterBatch && rts::render::ParticleSlotsEnabled\(\) && rts::UseParallelPipelines\(\);.*?if \(pointStream\)\s*\{\s*sortedRun.pointStream = true;' 'native point stream admission'
Require $text 'if \(pointStream\)\s*\{\s*auto \*hit = effectBatch \?\s*rts::render::TryBatchPointTexture\(W3DDisplay::m_assetManager, name.str\(\),\s*streamStats \? &m_foldedTextureNames : nullptr\) :\s*rts::render::TryPointTexture\(W3DDisplay::m_assetManager, name.str\(\)\);.*?if \(hit\) return hit;.*?calledOut = true;.*?return W3DDisplay::m_assetManager->Get_Texture\(retained.str\(\)\);.*?if \(stage && pendingPointCount && renderSerial == m_resetSerial\).*?texture == m_pointGroup->Peek_Texture\(\) && texture->Is_Initialized\(\);.*?if \(append && calledOut\).*?canCombineParticleEmitters\(texture\).*?DynamicVBAccessClass::Can_Append_Sorted_Vertices\(.*?if \(!append && renderSerial == m_resetSerial\)\s*\{\s*flushPointBatch\(\);' 'revalidate the live binding and sorted buffer after virtual lookup'
Require $text 'void W3DParticleSystemManager::reset\(\).*?\+\+m_resetSerial;.*?m_pointGroup->Set_Texture\(nullptr\);.*?const auto renderSerial = m_resetSerial;.*?if \(renderSerial != m_resetSerial\)\s*\{\s*if \(texture\) texture->Release_Ref\(\);\s*texture = nullptr;\s*return;\s*\}\s*if \(calledOut\) canBatch = immediate\(\);\s*\}\s*if \(stage\)\s*\{\s*points.copyTo\(batch.tail\(pendingPointCount\), count\);' 'manager reset invalidates captured texture work'
Require $text 'particleOptionEnabled\("RTS_EMITTER_AHEAD"\) &&\s*rts::render::IsEmitterBatchEnabled\(\) && rts::UseParallelPipelines\(\)\)' 'streak worker follows native admission'
Require $text 'particleOptionEnabled\("RTS_QUAD_STREAM"\) &&\s*rts::render::IsEmitterBatchEnabled\(\) && rts::UseParallelPipelines\(\);' 'native quad stream admission'
Require $text 'particleOptionEnabled\("RTS_EFFECT_STREAM"\) &&\s*rts::UseParallelPipelines\(\);' 'native effect stream admission'
Require $text 'm_effectPrep = rts::performance::Enabled\("RTS_EFFECT_PREP"\);' 'native effect preparation'
$streakText = [IO.File]::ReadAllText((Join-Path $SourceRoot 'Core/Libraries/Source/WWVegas/WW3D2/streakRender.cpp'))
Require $streakText 'static const bool effects = rts::performance::Enabled\("RTS_EFFECT_PREP"\);' 'consistent streak preparation'
$visit = (Get-Method '^\s*const auto hasMatchingNext = ') + ";`n"
$visit += (Get-Method '^\s*const auto probePointTexture = ') + ";`n"
$lookup = Get-Method '^\s*\{(?=\s*const bool flushFirst = stage)'
Require $lookup 'const bool flushFirst = stage && .*?Can_Append_Sorted_Vertices\(.*?const bool probed = sortedRun.microQuads && !flushFirst;\s*if \(probed\) texture = probePointTexture\(textureName\);\s*bool calledOut = false;\s*if \(!texture\).*?if \(!probed\).*?if \(auto \*hit = probePointTexture\(name\)\) return hit;' 'one current lookup after capacity admission'
[IO.Directory]::CreateDirectory($OutputRoot) | Out-Null
[IO.File]::WriteAllText((Join-Path $OutputRoot 'particle-batch-guard.inc'), $guard, [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText((Join-Path $OutputRoot 'particle-visit.inc'), $visit, [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText((Join-Path $OutputRoot 'particle-lookup.inc'), $lookup, [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText((Join-Path $OutputRoot 'particle-resume.inc'), $resume, [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText((Join-Path $OutputRoot 'emitter-commands.inc'), $emitter, [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText((Join-Path $OutputRoot 'pointgroup-submit.inc'), $helper, [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText((Join-Path $OutputRoot 'pointgroup-failure.inc'), $failure, [Text.UTF8Encoding]::new($false))
Write-Output 'Extracted actual point-group submit helper and checked both producer call sites'
