#requires -Version 7.4
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Instrument','Prepare','Record','Optimize')][string]$Phase,
    [Parameter(Mandatory)][string]$Work,
    [string]$Build,
    [string]$Runtime,
    [ValidatePattern('^[a-zA-Z0-9_-]{1,64}$')][string]$Run,
    [ValidateNotNull()][Nullable[int]]$ExitCode,
    [ValidatePattern('^[a-zA-Z0-9_-]{1,64}$')][string[]]$Runs,
    [ValidateSet(32,64)][int]$CounterBits = 64,
    [switch]$UseSizeHeuristics
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. "$PSScriptRoot\PgoHelpers.ps1"

function New-PgoDirectory([string]$Path) {
    if (Test-Path -LiteralPath $Path) { throw "Use a fresh directory, $Path already exists" }
    $null = New-Item -ItemType Directory -Path $Path
}

function Assert-PgoRuntime([string]$Path, $Training) {
    Assert-PgoNoProfiles $Path
    if ((Get-PgoHash "$Path\generalszh.exe") -cne $Training.exe -or
        (Get-PgoHash "$Path\pgort140.dll") -cne $Training.dll) {
        throw "Training EXE or pgort140.dll mismatch in $Path"
    }
}

$required = @{
    Instrument = @('Build')
    Prepare = @('Runtime','Run')
    Record = @('Run','ExitCode')
    Optimize = @('Runs')
}
foreach ($key in 'Build','Runtime','Run','ExitCode','Runs') {
    if ($PSBoundParameters.ContainsKey($key) -ne ($key -in $required[$Phase])) {
        throw "$Phase requires -Work and -$($required[$Phase] -join ' -')"
    }
}
if ($Phase -ne 'Instrument' -and $PSBoundParameters.ContainsKey('CounterBits')) {
    throw 'CounterBits applies only to Instrument'
}
if ($Phase -ne 'Optimize' -and $PSBoundParameters.ContainsKey('UseSizeHeuristics')) {
    throw 'UseSizeHeuristics applies only to Optimize'
}
if (!$IsWindows -or $Work -notmatch '^[a-z]:[\\/]' -or $Work -match '[,"]|[^\x20-\x7e]') {
    throw 'Use an absolute local Windows work path with ASCII characters and no commas'
}
$Work = [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath($Work))
$instrument = "$Work\Instrument"
$manifest = "$Work\inputs.json"
$origin = "$instrument\result.json"
$sourceRoot = [IO.Path]::GetFullPath("$PSScriptRoot\..\..")
if ($Phase -eq 'Instrument') {
    $Build = [IO.Path]::TrimEndingDirectorySeparator((Get-Item -LiteralPath $Build).FullName)
    $inputs = Get-PgoLinkManifest $Build
    Assert-PgoSeparate $Work @($sourceRoot, $inputs.source, $Build)
    New-PgoDirectory $Work
    New-PgoDirectory "$Work\captures"
    $inputs | ConvertTo-Json -Depth 5 -Compress | Set-Content -LiteralPath $manifest
} else {
    $training = Get-Content -LiteralPath $origin -Raw | ConvertFrom-Json -AsHashtable
    $inputs = Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json -AsHashtable
    Assert-PgoSeparate "$Work\captures" @($sourceRoot, $inputs.source, $inputs.build)
    if ($training.phase -ne 'Instrument' -or $training.work -ne $Work -or
        $training.inputs -cne (Get-PgoHash $manifest) -or $training.pgd -cne (Get-PgoHash "$instrument\generalszh.pgd") -or
        $training.pdb -cne (Get-PgoHash "$instrument\generalszh.pdb")) { throw 'Changed training inputs' }
    Assert-PgoRuntime $instrument $training
    $originHash = Get-PgoHash $origin
}
$inputHash = Get-PgoHash $manifest

# The caller stages the two training binaries, controls the workload and
# supplies its exit status. Neither capture phase runs any native programs.
if ($Phase -in 'Prepare','Record') {
    $dir = "$Work\captures\run-$Run"
    $capture = "$dir\profiles"
    Assert-PgoSeparate $capture @($sourceRoot, $inputs.source, $inputs.build)
    if ($Phase -eq 'Prepare') {
        $Runtime = (Get-Item -LiteralPath $Runtime).FullName
        Assert-PgoSeparate $Runtime @($sourceRoot, $inputs.source, $inputs.build, $Work)
        Assert-PgoRuntime $Runtime $training
        New-PgoDirectory $dir
        New-PgoDirectory $capture
        $prepared = [ordered]@{ run = $Run; origin = $originHash; runtime = $Runtime; startTicks = [datetime]::UtcNow.Ticks }
        $prepared | ConvertTo-Json | Set-Content -LiteralPath "$dir\prepared.json"
        return [pscustomobject]@{ Runtime = $Runtime; VCPROFILE_PATH = $capture }
    }
    $prepared = Get-Content -LiteralPath "$dir\prepared.json" -Raw | ConvertFrom-Json -AsHashtable
    if ($prepared.run -cne $Run -or $prepared.origin -cne $originHash) { throw 'Mismatched training run' }
    # Reserve the receipt once, including on failure. Retry with a fresh run.
    if (Test-Path -LiteralPath "$dir\record.json") { throw 'Recording attempt already exists for this run' }
    $null = New-Item -ItemType File -Path "$dir\record.json"
    if ($ExitCode) { throw "Training failed with exit $ExitCode" }
    Assert-PgoRuntime $prepared.runtime $training
    $files = Get-PgoCaptureFiles $capture $prepared.startTicks
    $record = [ordered]@{ prepared = (Get-PgoHash "$dir\prepared.json"); exitCode = $ExitCode; files = $files }
    $record | ConvertTo-Json | Set-Content -LiteralPath "$dir\record.json"
    return $record
}

function Assert-PgoInputs {
    $current = Get-PgoLinkManifest $inputs.build
    if ($inputHash -cne (Get-PgoHash $manifest) -or
        ($current | ConvertTo-Json -Depth 5 -Compress) -cne [IO.File]::ReadAllText($manifest).Trim()) {
        throw 'The donor, toolchain, scripts or link inputs changed'
    }
}

$profiles = @()
$out = if ($UseSizeHeuristics) { "$Work\OptimizeBalanced" } else { "$Work\$Phase" }
$bin = $inputs.bin
$pgd = "$out\generalszh.pgd"
$summary = ''
if ($Phase -eq 'Optimize') {
    Assert-PgoInputs
    if (!$Runs.Count) { throw 'Select at least one training run' }
    $profiles = @(Get-PgoProfiles $Work $Runs $originHash)
}
New-PgoDirectory $out
New-PgoDirectory "$out\tmp"
if ($Phase -eq 'Instrument') {
    $mode = "/FASTGENPROFILE:NOEXACT,COUNTER$CounterBits"
    Copy-Item -LiteralPath "$bin\pgort140.dll" -Destination $out
} else {
    $mode = if ($UseSizeHeuristics) { '/USEPROFILE' } else { '/USEPROFILE:AGGRESSIVE' }
    # pgomgr may consume its inputs. Merge only the selected copies, kept
    # separate from the PGD to prevent the linker's automatic discovery.
    New-PgoDirectory "$out\merge-inputs"
    Copy-Item -LiteralPath "$instrument\generalszh.pgd" -Destination $pgd
    if ((Get-PgoHash $pgd) -cne $training.pgd) { throw 'Changed training PGD' }
    $index = 0
    foreach ($item in $profiles) {
        ++$index
        $copy = "$out\merge-inputs\scenario$index.pgc"
        Copy-Item -LiteralPath $item.path -Destination $copy
        if ((Get-PgoHash $copy) -cne $item.hash) { throw 'Changed profile while copying' }
        $log = Invoke-PgoTool "$bin\pgomgr.exe" @('/merge', $copy, $pgd) $out "merge-$index.log"
        Assert-PgoMerge $log $copy
    }
    Assert-PgoNoProfiles $out
    $summary = Invoke-PgoTool "$bin\pgomgr.exe" @('/summary', $pgd) $out 'summary.log'
    if (!$summary.Trim() -or (Get-PgoHash $pgd) -ceq $training.pgd) { throw 'Empty PGD merge' }
    Copy-Item -LiteralPath $pgd -Destination "$out\merged.pgd"
}
$rsp = @($inputs.inputs | ForEach-Object { '"' + $_ + '"' })
$separator = if ($UseSizeHeuristics) { ':' } else { ',' }
$rsp += @('/nologo', '/version:0.0', $inputs.flags, '/out:generalszh.exe', '/implib:generalszh.lib',
    '/pdb:generalszh.pdb', ($mode + $separator + 'PGD="' + $pgd + '"'))
if ($rsp -match '[^\x20-\x7e]') { throw 'Use ASCII paths for MSVC response files' }
$rsp | Set-Content -LiteralPath "$out\link.rsp" -Encoding ascii
Assert-PgoNoProfiles $out
$link = Invoke-PgoTool "$bin\link.exe" @('@link.rsp') $out 'link.log'
Assert-PgoNoProfiles $out
Assert-PgoLink $link $out $summary
Assert-PgoInputs
$result = [ordered]@{
    phase = $Phase; work = $Work; inputs = $inputHash; mode = $mode; profiles = $profiles
    exe = (Get-PgoHash "$out\generalszh.exe"); pdb = (Get-PgoHash "$out\generalszh.pdb"); pgd = (Get-PgoHash $pgd)
}
if ($Phase -eq 'Instrument') {
    $result.dll = Get-PgoHash "$out\pgort140.dll"
    if ($result.dll -cne $inputs.hashes["$bin\pgort140.dll"]) { throw 'Changed PGO runtime' }
} else {
    $after = @(Get-PgoProfiles $Work $Runs $originHash)
    if ((Get-PgoHash $origin) -cne $originHash -or
        ($after | ConvertTo-Json) -cne ($profiles | ConvertTo-Json)) { throw 'Training data changed during optimization' }
    $result.merged = Get-PgoHash "$out\merged.pgd"
}
$result | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath "$out\result.json"
$result
