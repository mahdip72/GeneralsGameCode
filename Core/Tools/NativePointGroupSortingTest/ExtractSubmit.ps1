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
$helper = Get-Method '^static bool Submit_Native_Sorted_Quads\('
$pointText = $text
$text = [IO.File]::ReadAllText((Join-Path $SourceRoot 'Core/Libraries/Source/WWVegas/WW3D2/nativew3dgameclientcommands.cpp')).Replace("`r`n", "`n")
$failure = Get-Method '^void RecordGameRenderFailure\('
$text = $pointText
$normal = Get-Method '^void PointGroupClass::Render\('
$volume = Get-Method '^void PointGroupClass::RenderVolumeParticle\('
# These checks bind both actual call sites to the same committed exact-size
# helper, while the executable exercises the extracted helper and real sorter.
$gate = '(?s)#if defined\(_WIN64\)\s*if \(sort && PointMode == QUADS && rts::render::IsNativeGameRendererActive\(\)\)\s*\{\s*if \(!Submit_Native_Sorted_Quads\(PointVerts.Get_Sorted_Vertex_Data\(\),\s*static_cast<unsigned int>\(delta\),\s*PointVerts.FVF_Info\(\).Get_FVF_Size\(\),\s*PointVerts.FVF_Info\(\).Get_FVF\(\),\s*SortingQuads \? SortingQuads->Get_Index_Data\(\) : nullptr,\s*SortingQuads \? SortingQuads->Get_Initialized_Index_Count\(\) : 0U\)\)\s*\{\s*break;\s*\}\s*current \+= delta;\s*continue;\s*\}\s*#endif'
foreach ($pair in @(@('normal',$normal), @('volume',$volume))) {
    $name = $pair[0]; $body = $pair[1]
    $expectedGate = $gate
    if ($name -eq 'normal') {
        $expectedGate = $gate.Replace('0U\)\)', '0U,\s*snapshotView \? &capturedView : nullptr\)\)').Replace(
            '\s*#endif', '\s*if \(snapshotView\) \{\s*(?://[^\n]*\s*)*rts::render::RecordGameRenderFailure\(rts::render::RENDER_RESULT_FAILED\);\s*break;\s*\}\s*#endif')
        Require $body 'GetGameTransformChecked\(.*?const bool snapshotView = checkRun && billboardOwner && billboardOwner->Get\(\) &&\s*run->pipeline.shaderBits == Shader.Get_Bits\(\) &&\s*Matches_Sorted_Billboard_State\(.*?if \(!snapshotView\)\s*#endif\s*rts::render::SetGameTransform\(rts::render::GAME_TRANSFORM_VIEW, identity\)' 'pinned repeat guard'
        Require $body 'Texture->Is_Initialized\(\) && !Texture->Is_Procedural\(\) &&\s*typeid\(\*Texture\) == typeid\(TextureClass\)\)\s*billboardOwner.emplace\(\);' 'exact texture guard'
        Require $body 'GAME_TRANSFORM_VIEW, identity\);.*?const bool changeShader = checkRun && !snapshotView &&\s*run->pipeline.shaderBits != Shader.Get_Bits\(\);.*?if \(changeShader && Texture && Texture->Is_Initialized\(\) &&\s*!Texture->Is_Procedural\(\) && typeid\(\*Texture\) == typeid\(TextureClass\)\)\s*allowTransition = true;.*?checkRun && \(!changeShader \|\| allowTransition\) &&\s*Matches_Sorted_Billboard_State\(\*run, PointMaterial\)' 'transition revalidation after view publication'
        Require $body 'if \(reuse\) \{\s*if \(changeShader\)\s*rts::render::SetGameShader\(Shader\);.*?if \(changeShader && rts::render::HasLegacyStatePublicationFailure\(\)\)\s*rts::render::SetGameTexture\(0, Texture\);\s*else\s*Texture->Bind_Repeated_Billboard\(\);' 'shader transition and texture failure fallback'
        Require $body 'if \(snapshotView\) \{\s*rts::render::RenderMatrix4 liveView;.*?GetTrackedLegacyTransform\(.*?memcmp\(liveView.values, capturedView.values,.*?return;.*?run->ready = false;.*?SetGameTransform\(rts::render::GAME_TRANSFORM_VIEW, view\)' 'conditional view restore'
    }
    Require $body $expectedGate "$name native quad gate/capture"
    Require $body 'delta\s*=\s*MIN\(vnum-current,MAX_VB_SIZE\)' "$name chunk ceiling"
    Require $body '(?s)Lock\.Commit\(\).*?Submit_Native_Sorted_Quads.*?SetGameIndexBuffer.*?DrawGameSortedTriangles.*?DrawGameTriangles' "$name commit and legacy fallback order"
}
Require $normal 'const bool sort = Billboard\s*&&.*?Shader.Get_Dst_Blend_Func\(\).*?Shader.Get_Alpha_Test\(\).*?WW3D::Is_Sorting_Enabled\(\)' 'normal sort policy'
Require $volume 'const bool sort = \(Shader.Get_Dst_Blend_Func\(\).*?Shader.Get_Alpha_Test\(\).*?WW3D::Is_Sorting_Enabled\(\)' 'volume sort policy'
$text = [IO.File]::ReadAllText((Join-Path $SourceRoot 'Core/GameEngineDevice/Source/W3DDevice/GameClient/W3DParticleSys.cpp'))
$guard = Get-Method '^static bool canCombineParticleEmitters\('
Require $text 'const bool defer = count < MAX_POINTS_PER_GROUP &&\s*\(canBatch \|\| \(sortedBillboard && sys->m_particleType == ParticleSystemInfo::PARTICLE &&\s*hasMatchingNext\(\)\)\) && canCombineParticleEmitters\(texture\);' 'shared immediate and sorted emitter guard'
Require $text 'TextureClass \*texture = W3DDisplay::m_assetManager->Get_Texture\(textureName.str\(\)\);\s*if \(stage\)\s*\{\s*if \(pendingPointCount != 0 && \(!texture \|\| texture != m_pointGroup->Peek_Texture\(\) \|\|\s*!texture->Is_Initialized\(\)\)\)\s*flushPointBatch\(\);' 'per-emitter binding revalidation'
[IO.Directory]::CreateDirectory($OutputRoot) | Out-Null
[IO.File]::WriteAllText((Join-Path $OutputRoot 'particle-batch-guard.inc'), $guard, [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText((Join-Path $OutputRoot 'pointgroup-submit.inc'), $helper, [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText((Join-Path $OutputRoot 'pointgroup-failure.inc'), $failure, [Text.UTF8Encoding]::new($false))
Write-Output 'Extracted actual point-group submit helper and checked both producer call sites'
