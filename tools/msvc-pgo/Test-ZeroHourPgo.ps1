#requires -Version 7.4
# Offline Windows test. Use text fixtures for every binary and native command.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. "$PSScriptRoot\PgoHelpers.ps1"

function Assert-Rejected([scriptblock]$Action, [string]$Expected) {
    try { & $Action } catch {
        if ($_.Exception.Message -match $Expected) { return }
        throw
    }
    throw "Expected rejection matching $Expected"
}

$root = [IO.Directory]::CreateTempSubdirectory('zh-pgo-').FullName
try {
    $work = "$root\pgo work"
    $runtime = "$root\runtime"
    $build = "$root\build"
    $tools = "$root\source\tools\msvc-pgo"
    $null = New-Item -ItemType Directory -Path $runtime,$build,$tools
    $rules = "$build\rules.ninja"
    $graph = "$build\impl-Release.ninja"
    @'
rule CXX_EXECUTABLE_LINKER__z_generals_Release
  command = cmd /C "$PRE_LINK && link.exe /nologo @$RSP_FILE  /out:$TARGET_FILE /implib:$TARGET_IMPLIB /pdb:$TARGET_PDB /version:0.0 $LINK_FLAGS && $POST_BUILD"
  description = Linking CXX executable $TARGET_FILE
  rspfile = $RSP_FILE
  rspfile_content = $in_newline $LINK_PATH $LINK_LIBRARIES
'@ | Set-Content -LiteralPath $rules
    $obj = 'GeneralsMD\Code\Main\CMakeFiles\z_generals.dir\Release'
    $template = @"
build $obj\WinMain.cpp.obj: CXX_COMPILER__z_generals_unscanned_Release WinMain.cpp
  FLAGS = /O2 /DNDEBUG /GL /Ob3 /fp:precise

build GeneralsMD\Release\generalszh.exe: CXX_EXECUTABLE_LINKER__z_generals_Release $obj\cmake_pch.cxx.obj $obj\WinMain.cpp.obj $obj\RTS.RC.res | engine.lib
  CONFIG = Release
  LINK_FLAGS = /machine:x64 /INCREMENTAL:NO /DEBUG /OPT:REF /OPT:ICF /subsystem:windows /NODEFAULTLIB:libci.lib /MANIFEST:NO /LTCG /CGTHREADS:2
  LINK_LIBRARIES = engine.lib "Third Party\sdk.lib" engine.lib
  PRE_LINK = cd .
  POST_BUILD = cd .
"@
    $template | Set-Content -LiteralPath $graph
    $edge = Read-PgoLinkEdge $graph $rules
    if ($edge.inputs[3..5] -join ',' -cne 'engine.lib,Third Party\sdk.lib,engine.lib') { throw 'Lost link order' }
    $template.Replace('/LTCG','/LTCG /OUT:other.exe') | Set-Content -LiteralPath $graph
    Assert-Rejected { Read-PgoLinkEdge $graph $rules } 'link flags'
    $template.Replace('/fp:precise','/fp:fast') | Set-Content -LiteralPath $graph
    Assert-Rejected { Read-PgoLinkEdge $graph $rules } 'compile options'

    $script = "$tools\Invoke-ZeroHourPgo.ps1"
    Copy-Item -LiteralPath "$PSScriptRoot\Invoke-ZeroHourPgo.ps1" -Destination $script
    Set-Content -LiteralPath "$build\pgort140.dll" -Value 'fixture'
    # Shadow only the two MSVC adapters in the disposable script copy.
    @'
function Get-PgoLinkManifest($Build) {
    [ordered]@{ build = $Build; source = "$root\source"; bin = $Build; flags = '/LTCG'
        inputs = @('game.obj', 'engine.lib', 'engine.lib')
        hashes = @{ "$Build\pgort140.dll" = (Get-PgoHash "$Build\pgort140.dll") } }
}
function Invoke-PgoTool($Program, $Arguments, $OutDir, $Log) {
    switch ($Arguments[0]) {
        '/merge' {
            $copy = $Arguments[1]
            Add-Content -LiteralPath $Arguments[2] -Value (Get-Content -LiteralPath $copy)
            Remove-Item -LiteralPath $copy
            "Merging $copy" + [Environment]::NewLine + '  0.0% of the counts were dropped due to overflow.'
        }
        '/summary' { 'Dynamic instructions: 100' }
        '@link.rsp' {
            foreach ($ext in 'exe','pdb','pgd') { Add-Content -LiteralPath "$OutDir\generalszh.$ext" -Value 'fixture' }
            '100 of 100 instructions (100.0%) were optimized using profile data' + [Environment]::NewLine + 'Finished generating code'
        }
        default { throw "Unexpected invocation $Program" }
    }
}
'@ | Set-Content -LiteralPath "$tools\PgoHelpers.ps1"
    Assert-Rejected { & $script Instrument -Work $work -Build $build -UseSizeHeuristics } 'only to Optimize'
    Assert-Rejected { & $script Optimize -Work $work -Runs one -CounterBits 32 } 'only to Instrument'
    $short = & $script Instrument -Work "$root\probe32" -Build $build -CounterBits 32
    if ($short.mode -cne '/FASTGENPROFILE:NOEXACT,COUNTER32' -or
        (Get-Content "$root\probe32\Instrument\link.rsp" -Tail 1) -cne
        ('/FASTGENPROFILE:NOEXACT,COUNTER32,PGD="' + $root + '\probe32\Instrument\generalszh.pgd"')) {
        throw 'Wrong counter size'
    }
    $training = & $script Instrument -Work $work -Build $build
    if ($training.mode -cne '/FASTGENPROFILE:NOEXACT,COUNTER64') { throw 'Changed training default' }
    foreach ($name in 'generalszh.exe','pgort140.dll') { Copy-Item -LiteralPath "$work\Instrument\$name" -Destination $runtime }
    Assert-Rejected { & $script Instrument -Work $work -Build $build } 'fresh directory'
    $null = & $script Prepare -Work $work -Run failed -Runtime $runtime
    Assert-Rejected { & $script Record -Work $work -Run failed -ExitCode 1 } 'Training failed'
    Assert-Rejected { & $script Record -Work $work -Run failed -ExitCode 0 } 'exists'
    $null = & $script Prepare -Work $work -Run empty -Runtime $runtime
    Assert-Rejected { & $script Record -Work $work -Run empty -ExitCode 0 } 'No training profiles'
    $stale = & $script Prepare -Work $work -Run stale -Runtime $runtime
    $old = "$($stale.VCPROFILE_PATH)\generalszh!1.pgc"
    Set-Content -LiteralPath $old -Value 'old'
    [IO.File]::SetLastWriteTimeUtc($old, [datetime]::UtcNow.AddMinutes(-1))
    Assert-Rejected { & $script Record -Work $work -Run stale -ExitCode 0 } 'stale capture'
    $null = & $script Prepare -Work $work -Run mismatch -Runtime $runtime
    Add-Content -LiteralPath "$runtime\generalszh.exe" -Value 'different executable'
    Assert-Rejected { & $script Record -Work $work -Run mismatch -ExitCode 0 } 'mismatch in'
    Copy-Item -LiteralPath "$work\Instrument\generalszh.exe" -Destination $runtime
    foreach ($run in 'one','two','extra') {
        $setup = & $script Prepare -Work $work -Run $run -Runtime $runtime
        Set-Content -LiteralPath "$($setup.VCPROFILE_PATH)\generalszh!1.pgc" -Value $run
        $null = & $script Record -Work $work -Run $run -ExitCode 0
    }
    Assert-Rejected { & $script Optimize -Work $work -Runs one,one } 'duplicate profile'
    Add-Content -LiteralPath "$($setup.VCPROFILE_PATH)\generalszh!1.pgc" -Value 'changed'
    Assert-Rejected { & $script Optimize -Work $work -Runs extra } 'Changed or duplicate'
    $result = & $script Optimize -Work $work -Runs two,one
    if ($result.profiles.Count -ne 2 -or (Get-Content "$work\Optimize\merged.pgd") -join ',' -ne 'fixture,two,one' -or
        (Get-PgoHash "$work\Instrument\generalszh.pgd") -ne $training.pgd) { throw 'Unexpected profile merge' }
    if ($result.mode -cne '/USEPROFILE:AGGRESSIVE' -or
        (Get-Content "$work\Optimize\link.rsp" -Tail 1) -cne
        ('/USEPROFILE:AGGRESSIVE,PGD="' + $work + '\Optimize\generalszh.pgd"')) { throw 'Changed optimization default' }
    $balanced = & $script Optimize -Work $work -Runs two,one -UseSizeHeuristics
    if ($balanced.mode -cne '/USEPROFILE' -or $balanced.merged -cne $result.merged -or
        (Get-Content "$work\OptimizeBalanced\link.rsp" -Tail 1) -cne
        ('/USEPROFILE:PGD="' + $work + '\OptimizeBalanced\generalszh.pgd"') -or
        (Get-PgoHash "$work\Optimize\generalszh.pgd") -cne $result.pgd -or
        (Get-PgoHash "$work\Instrument\generalszh.pgd") -cne $training.pgd) { throw 'Profile comparison changed inputs' }
    Assert-Rejected { & $script Optimize -Work $work -Runs two,one -UseSizeHeuristics } 'fresh directory'
    Add-Content -LiteralPath "$build\pgort140.dll" -Value 'changed'
    Assert-Rejected { & $script Optimize -Work $work -Runs one } 'toolchain'
    Assert-Rejected { Assert-PgoMerge "Merging file" 'file' } 'dropped counts'
    $ok = '100 of 100 instructions (100.0%) were optimized using profile data' + [Environment]::NewLine + 'Finished generating code'
    Assert-Rejected { Assert-PgoLink $ok $work 'Dynamic instructions: 99' } 'coverage'
    Assert-Rejected { Assert-PgoLink ("warning " + $ok) $work 'Dynamic instructions: 100' } 'diagnostics'
    'Zero Hour PGO offline checks passed'
} finally {
    if ([IO.Path]::GetDirectoryName($root) -eq [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetTempPath()) -and
        [IO.Path]::GetFileName($root).StartsWith('zh-pgo-')) {
        Remove-Item -LiteralPath $root -Force -Recurse
    }
}
