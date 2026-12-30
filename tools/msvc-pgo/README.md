# Profile-guided optimization for Zero Hour

This optional tool relinks a completed native x64 Release build. Ordinary CMake
builds are unchanged. Use PowerShell 7.4+ in a Visual Studio 2022 x64 Native
Tools environment with MSVC PGO tools installed. The tool accepts the project's
Ninja Multi-Config response-file link rule and checks English MSVC diagnostics.
Use short local ASCII paths without commas. Keep the donor and toolchain
unchanged throughout. Use a new work directory outside the source and build
trees for each experiment. Avoid junctions or symlinks in these paths.

## 1. Instrument

Run from the repository root. Choose external paths appropriate to your host.
Skip the CMake commands if you already have a matching LTCG donor.

```powershell
$build = Join-Path $env:TEMP 'zh-release-ltcg'
$work = Join-Path $env:TEMP 'zh-pgo-01'
$pgo = '.\tools\msvc-pgo\Invoke-ZeroHourPgo.ps1'
cmake --preset x64-zerohour-product -B $build -DRTS_BUILD_OPTION_LTCG=ON
cmake --build $build --config Release --target z_generals
& $pgo Instrument -Work $work -Build $build
```

The tool reads the Release link edge, preserves library order and duplicates,
and hashes the explicit inputs, donor EXE/PDB, generated build files, scripts
and MSVC tools in `inputs.json`. Keep your own source revision and build log
with this record. A binary hash alone cannot establish its source revision.

## 2. Train

Copy `Instrument\generalszh.exe` and `Instrument\pgort140.dll` into a
**disposable** game runtime with isolated user data. Supply that runtime's path
as `$runtime`. Prepare a fresh run before each representative workload.

```powershell
$run = & $pgo Prepare -Work $work -Run battle -Runtime $runtime
```

Have your trainer run the prepared executable in that directory with the child
environment variable `VCPROFILE_PATH` set to `$run.VCPROFILE_PATH`. Wait for
normal exit, restore any inherited environment changes and pass the observed
process exit code as `$exitCode`. The tool never starts the game or configures
profiles. Record checks the supplied status, executable and DLL hashes and
fresh, nonempty PGCs. You are responsible for verifying which process ran
and whether the scenario completed. Instrumented timings do not measure
optimized performance.

```powershell
& $pgo Record -Work $work -Run battle -ExitCode $exitCode
```

## 3. Optimize

```powershell
& $pgo Optimize -Work $work -Runs battle
```

Use `-Runs battle,menu` to include a second recorded run. Only selected PGC
copies are merged into a copy of the instrumented PGD. The recipe uses
`/FASTGENPROFILE:NOEXACT,COUNTER64` then `/USEPROFILE:AGGRESSIVE`.
Inspect `Optimize\result.json`, merge logs, `summary.log` and `link.log`.
Success requires no reported overflow and full dynamic instruction coverage
matching the PGD summary. Benchmark `Optimize\generalszh.exe` separately
against the donor in a matching isolated runtime. A successful link does
not establish an FPS improvement.

## Compare build choices

To compare both optimization modes with the same captures, add
`-UseSizeHeuristics` to a second Optimize call. This uses
[`/USEPROFILE`](https://learn.microsoft.com/en-us/cpp/build/reference/useprofile)
and writes a fresh `OptimizeBalanced` directory. Check both receipts and
benchmark both executables using identical scenarios. Keep the faster one only
if frame pacing, visual fidelity, and replay verification pass.

To test [32-bit counters](https://learn.microsoft.com/en-us/cpp/build/reference/genprofile-fastgenprofile-generate-profiling-instrumented-build),
start a fresh Instrument run with `-CounterBits 32` and retrain. The default is
64 bits. A merge reporting any dropped counts still fails.

Run `.\tools\msvc-pgo\Test-ZeroHourPgo.ps1` for offline checks with mock
native tools.
