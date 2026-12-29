#requires -Version 7.4
# Helpers for Invoke-ZeroHourPgo.ps1 and its offline checks.

function Get-PgoHash([string]$Path) {
    $file = Get-Item -LiteralPath $Path -Force
    if ($file.PSIsContainer -or !$file.Length -or $file.LinkType) { throw "Expected a regular nonempty file at $Path" }
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}

function Assert-PgoSeparate([string]$Path, [string[]]$Roots) {
    for ($dir = [IO.DirectoryInfo]::new($Path); $dir; $dir = $dir.Parent) {
        if ($dir.Exists -and $dir.LinkType) { throw "Choose a directory without junctions or symbolic links at $dir" }
    }
    foreach ($root in $Roots) {
        $relative = [IO.Path]::GetRelativePath($root, $Path)
        if (![IO.Path]::IsPathRooted($relative) -and $relative -notmatch '^\.\.(\\|$)') {
            throw "Choose a directory outside $root"
        }
    }
}

# Accept the product link rule only. Never evaluate Ninja or shell commands,
# inherit output destinations, or reconstruct a library list from the filesystem.
function Read-PgoLinkEdge([string]$Graph, [string]$Rules) {
    $main = @(Select-String -LiteralPath $Graph -Pattern '^build GeneralsMD\\Code\\Main\\CMakeFiles\\z_generals\.dir\\Release\\WinMain\.cpp\.obj: ' -Context 0,6)
    if ($main.Count -ne 1) { throw 'Expected one Zero Hour Release entry point' }
    $options = ($main[0].Context.PostContext -cmatch '^  FLAGS = ') -split '\s+'
    foreach ($flag in '/O2','/DNDEBUG','/GL','/Ob3','/fp:precise') {
        if ($options -cnotcontains $flag -or $options -cmatch '^[-/](?:GL-|Od|Ob[012]|fp:(?!precise$).+)$') {
            throw 'Expected the native Release LTCG compile options'
        }
    }
    $rule = @(Select-String -LiteralPath $Rules -Pattern '^rule CXX_EXECUTABLE_LINKER__z_generals_Release$' -Context 0,4)
    if ($rule.Count -ne 1 -or !$rule[0].Context.PostContext[0].EndsWith(
        'link.exe /nologo @$RSP_FILE  /out:$TARGET_FILE /implib:$TARGET_IMPLIB /pdb:$TARGET_PDB /version:0.0 $LINK_FLAGS && $POST_BUILD"') -or
        $rule[0].Context.PostContext[3].Trim() -cne 'rspfile_content = $in_newline $LINK_PATH $LINK_LIBRARIES') {
        throw 'Expected the CMake Ninja response-file rule for z_generals Release'
    }
    $edge = @(Select-String -LiteralPath $Graph -Pattern '^build GeneralsMD\\Release\\generalszh\.exe: CXX_EXECUTABLE_LINKER__z_generals_Release (.+?) \|' -Context 0,16)
    if ($edge.Count -ne 1) { throw 'Expected one Zero Hour Release link' }
    $objects = $edge[0].Matches[0].Groups[1].Value -split '\s+'
    $fields = @{}
    foreach ($line in $edge[0].Context.PostContext) {
        if (!$line) { break }
        if ($line -cnotmatch '^  (\w+) = (.*)$') { throw "Unexpected Ninja field $line" }
        $fields.Add($Matches[1], $Matches[2])
    }
    if ($fields.CONFIG -cne 'Release' -or $fields['LINK_PATH'] -or $fields['MANIFESTS'] -or
        $fields.POST_BUILD -cne 'cd .' -or $fields.PRE_LINK -cne 'cd .' -or
        $objects.Count -ne 3 -or ($objects | Sort-Object -Unique).Count -ne 3 -or
        $objects -notmatch '^GeneralsMD\\Code\\Main\\CMakeFiles\\z_generals\.dir\\Release\\(?:cmake_pch\.cxx\.obj|WinMain\.cpp\.obj|RTS\.RC\.res)$') {
        throw 'Unsupported Zero Hour Release link inputs or pre/post link steps'
    }
    $required = '/machine:x64 /INCREMENTAL:NO /DEBUG /OPT:REF /OPT:ICF /subsystem:windows /NODEFAULTLIB:libci.lib /MANIFEST:NO /LTCG /CGTHREADS:2'
    if (Compare-Object ($required.Split(' ') | Sort-Object) ($fields.LINK_FLAGS -split '\s+' | Sort-Object -Unique)) {
        throw "Unexpected Release link flags $($fields.LINK_FLAGS)"
    }
    $libraries = @([regex]::Matches($fields.LINK_LIBRARIES, '"[^"]+"|\S+') | ForEach-Object { $_.Value.Trim('"') })
    if (!$libraries.Count -or $libraries -notmatch '^(?:[A-Za-z]:\\)?[\w \\().+-]+\.lib$') {
        throw 'Unsupported Release library list'
    }
    @{ flags = $fields.LINK_FLAGS; inputs = $objects + $libraries }
}

function Get-PgoLinkManifest([string]$Build) {
    foreach ($name in 'LINK','_LINK_','CL','_CL_','VCPROFILE_PATH','PogoSafeMode','VCPROFILE_ALLOC_SCALE') {
        if ([Environment]::GetEnvironmentVariable($name)) { throw "Remove inherited option $name" }
    }
    if (!$env:VCToolsInstallDir -or !$env:LIB) { throw 'Run in an x64 MSVC developer shell' }
    $bin = Join-Path $env:VCToolsInstallDir 'bin\Hostx64\x64'
    $libDirs = $env:LIB.Split(';', [StringSplitOptions]::RemoveEmptyEntries)
    if ($libDirs -notcontains (Join-Path $env:VCToolsInstallDir 'lib\x64') -or $libDirs -notmatch '^[a-z]:\\') {
        throw 'Expected absolute MSVC x64 library paths'
    }
    $cache = "$Build\CMakeCache.txt"
    $graph = "$Build\CMakeFiles\impl-Release.ninja"
    $rules = "$Build\CMakeFiles\rules.ninja"
    $settings = [IO.File]::ReadAllLines($cache)
    $required = @('CMAKE_GENERATOR:INTERNAL=Ninja Multi-Config','RTS_BUILD_OPTION_LTCG:BOOL=ON',
        'RTS_BUILD_ZEROHOUR_PRODUCT:BOOL=ON','RTS_BUILD_OPTION_ASAN:BOOL=OFF','RTS_BUILD_OPTION_DEBUG:BOOL=OFF',
        'RTS_BUILD_OPTION_PROFILE:BOOL=OFF','RTS_BUILD_OPTION_PROFILE_TRACY:BOOL=OFF',
        "CMAKE_CACHEFILE_DIR:INTERNAL=$Build","CMAKE_CXX_COMPILER:FILEPATH=$bin\cl.exe",
        "CMAKE_C_COMPILER:FILEPATH=$bin\cl.exe","CMAKE_LINKER:FILEPATH=$bin\link.exe")
    foreach ($entry in $required) {
        if ($settings -notcontains $entry.Replace('\','/')) { throw "Donor build requires $entry" }
    }
    $source = ($settings -match '^CMAKE_HOME_DIRECTORY:INTERNAL=')[0].Split('=', 2)[1]
    $edge = Read-PgoLinkEdge $graph $rules
    $files = [ordered]@{}
    $inputs = foreach ($name in $edge.inputs) {
        if ($name.Contains('\')) { $path = [IO.Path]::GetFullPath($name, $Build) }
        else {
            $paths = @($libDirs | ForEach-Object { "$_\$name" } | Where-Object { [IO.File]::Exists($_) })
            if ($paths.Count -ne 1) { throw "Expected exactly one match for $name in LIB" }
            $path = $paths[0]
        }
        if (!$files.Contains($path)) { $files[$path] = Get-PgoHash $path }
        $path
    }
    foreach ($path in $cache,$graph,$rules,"$Build\GeneralsMD\Release\generalszh.exe","$Build\GeneralsMD\Release\generalszh.pdb",
        "$PSScriptRoot\PgoHelpers.ps1","$PSScriptRoot\Invoke-ZeroHourPgo.ps1",
        "$bin\cl.exe","$bin\link.exe","$bin\c2.dll","$bin\pgomgr.exe","$bin\pgodb140.dll","$bin\pgort140.dll") {
        $files[$path] = Get-PgoHash $path
    }
    [ordered]@{ build = $Build; source = $source; bin = $bin; lib = $env:LIB; flags = $edge.flags; inputs = $inputs; hashes = $files }
}

function Invoke-PgoTool([string]$Program, [string[]]$Arguments, [string]$OutDir, [string]$Log) {
    $start = [Diagnostics.ProcessStartInfo]::new($Program)
    $start.WorkingDirectory = $OutDir
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.Environment['VSLANG'] = '1033'
    $start.Environment['TEMP'] = $start.Environment['TMP'] = "$OutDir\tmp"
    foreach ($arg in $Arguments) { $start.ArgumentList.Add($arg) }
    $process = [Diagnostics.Process]::Start($start)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $process.WaitForExit()
        $text = $stdout.Result + [Environment]::NewLine + $stderr.Result
        [IO.File]::WriteAllText("$OutDir\$Log", $text)
        if ($process.ExitCode) { throw "MSVC exited with $($process.ExitCode), inspect $OutDir\$Log" }
        $text
    } finally { $process.Dispose() }
}

function Assert-PgoMerge([string]$Text, [string]$Copy) {
    if ($Text -match '(?im)(?:^|\s)(warning|error|fatal)\b' -or
        ([regex]::Matches($Text, '(?m)^Merging ')).Count -ne 1 -or
        ($Text -split '\r?\n') -cnotcontains "Merging $Copy" -or
        $Text -notmatch '(?m)  0\.0% of the counts were dropped due to overflow\.\r?$') {
        throw "Unexpected merge diagnostics or dropped counts for $Copy"
    }
}

function Assert-PgoLink([string]$Text, [string]$OutDir, [string]$Summary) {
    $warnings = @($Text -split '\r?\n' | Where-Object { $_ -match '(?:^|\s)(warning|error|fatal)\b' })
    $expected = "PGOMGR : warning PG0188: No .PGC files matching '$OutDir\generalszh!*.pgc' were found."
    if (($warnings.Count -and (!$Summary -or $warnings.Count -ne 1 -or $warnings[0] -cne $expected)) -or
        $Text -match '(?m)^Merging ' -or $Text -notmatch '(?m)^Finished generating code\s*$') {
        throw "Unexpected diagnostics, implicit merge or incomplete link in $OutDir\link.log"
    }
    if ($Summary) {
        if ($Summary -match '(?im)^PGOMGR\s+: (warning|error|fatal)\b' -or
            $Summary -notmatch '(?m)^Dynamic instructions: ([1-9]\d*)\r?$') { throw 'Invalid PGD summary' }
        $total = $Matches[1]
        if ($Text -notmatch "(?m)^$total of $total instructions \(100\.0%\) were optimized using profile data") {
            throw 'Incomplete profile coverage or mismatched PGD summary'
        }
    }
}

function Assert-PgoNoProfiles([string]$Directory) {
    if (Get-ChildItem -LiteralPath $Directory -Force -Filter '*.pgc') { throw "Stray PGC in $Directory" }
}

function Get-PgoCaptureFiles([string]$Directory, [long]$StartTicks) {
    if ((Get-Item -LiteralPath $Directory).LinkType) { throw "Redirected capture directory $Directory" }
    $files = [ordered]@{}
    foreach ($file in Get-ChildItem -LiteralPath $Directory -Force | Sort-Object Name) {
        if ($file.Name -notmatch '^generalszh![0-9]+\.pgc$' -or $file.LastWriteTimeUtc.Ticks -lt $StartTicks) {
            throw "Invalid or stale capture $($file.FullName)"
        }
        $files[$file.Name] = Get-PgoHash $file.FullName
    }
    if (!$files.Count) { throw "No training profiles in $Directory" }
    $files
}

function Get-PgoProfiles([string]$Work, [string[]]$Runs, [string]$Origin) {
    $seen = @{}
    foreach ($run in $Runs) {
        $dir = "$Work\captures\run-$run"
        $receipt = Get-Content -LiteralPath "$dir\record.json" -Raw | ConvertFrom-Json -AsHashtable
        $prepared = Get-Content -LiteralPath "$dir\prepared.json" -Raw | ConvertFrom-Json -AsHashtable
        if ($prepared.run -cne $run -or $prepared.origin -cne $Origin -or $receipt.exitCode -ne 0 -or
            $receipt.prepared -cne (Get-PgoHash "$dir\prepared.json")) { throw "Invalid training origin for $run" }
        $files = Get-PgoCaptureFiles "$dir\profiles" $prepared.startTicks
        if ($files.Count -ne $receipt.files.Count) { throw "Changed capture set for $run" }
        foreach ($item in $files.GetEnumerator()) {
            if ($item.Value -cne $receipt.files[$item.Key] -or $seen.ContainsKey($item.Value)) {
                throw "Changed or duplicate profile $run/$($item.Key)"
            }
            $seen.Add($item.Value, $true)
            [ordered]@{ path = "$dir\profiles\$($item.Key)"; hash = $item.Value; record = (Get-PgoHash "$dir\record.json") }
        }
    }
}
