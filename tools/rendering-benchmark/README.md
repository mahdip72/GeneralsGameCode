# Rendering benchmark analyzer

This Python package reads benchmark captures and produces JSON reports for rendered battles and offscreen menu runs. It leaves the captured data unchanged.

The `mechanized_512` profile uses R2 Mechanized Arena. The other five named profiles and the default workload use Fortress.

## Files and runtime

The package includes:

- `analyze_r1.py` parses per-run evidence and compares replicate groups.
- `test_analyze_r1.py` contains synthetic parser and comparison checks.
- `analyze_offscreen.py` analyzes native offscreen timing and phase markers.
- `test_analyze_offscreen.py` contains synthetic offscreen analyzer checks.
- `README.md` documents usage, evidence requirements, and interpretation limits.

Use CPython 3.12. The analyzers and their tests use the Python standard library.

## Usage

From the repository root, substitute local paths for the uppercase placeholders:

```powershell
python tools/rendering-benchmark/analyze_r1.py analyze RUN_DIRECTORY
python tools/rendering-benchmark/analyze_r1.py compare --baseline BASELINE_A BASELINE_B --candidate CANDIDATE_A CANDIDATE_B
```

Each comparison group requires at least two distinct run directories. To run the synthetic suite, change into `tools/rendering-benchmark` and run:

```powershell
python -m unittest -v test_analyze_r1.py
```

The synthetic tests check parser behavior and do not measure game performance. They create disposable fixtures in Python's default temporary directory. To choose another location, set TEMP, TMP and TMPDIR for the test process to the same writable directory and verify the resolved tempfile location before running the suite.

## Visible animated menu benchmark

For 64-bit Zero Hour, use the installed runtime, isolated profile and menu command below with `GGC_BENCHMARK_OFFSCREEN` unset. Supply `-win`, `-xres 1920`, `-yres 1080` and `-renderer d3d11` exactly once. Keep `-nologo` for the documented launch. Fullscreen, missing or conflicting display options, and an invalid profile fail before game initialization. From shell readiness onward, a change away from windowed 1920x1080 native D3D11 fails the run.

## Invisible offscreen benchmark

This benchmark runs a 64-bit Zero Hour build with the native hardware D3D11 renderer, a hidden window, and a 1920×1080 offscreen render target. Start after any existing game or headless replay has exited. Use the installed profile launcher for a runtime containing the candidate, its assets, `launcher.exe`, and `launcher.lcf`. Ensure the installation path resolves to that runtime.

For each run, create fresh, writable profile and timing directories. Set the profile value to the complete isolated profile directory, using an existing absolute drive path without reparse-point components. Stage the test `Options.ini` in that profile and keep settings consistent between runs. Set `FPSLimit = no` there for an uncapped menu. Use a dedicated shell to scope the environment settings to the benchmark. Substitute the absolute paths and run one launcher command.

```powershell
$runtime = 'INSTALLED_ZERO_HOUR_DIRECTORY'
$env:RTS_STAGE5_VALIDATION_PROFILE_ROOT = 'ABSOLUTE_PROFILE_DIRECTORY'
$env:RTS_PRESENT_FRAME_TIMING_DIR = 'ABSOLUTE_TIMING_DIRECTORY'
$env:GGC_BENCHMARK_OFFSCREEN = '1'
Remove-Item Env:GGC_BENCHMARK_OFFSCREEN_MIX -ErrorAction SilentlyContinue
$env:GGC_PROFILE_LAUNCH_WAIT = '1'
Remove-Item Env:GGC_BENCHMARK_OFFSCREEN_CAPTURE, Env:GGC_BENCHMARK_OFFSCREEN_CAPTURE_FRAME, Env:GGC_BENCHMARK_OFFSCREEN_CAPTURE_LOGIC -ErrorAction SilentlyContinue
Remove-Item Env:RTS_RENDER_VISUAL_CAPTURE_SAMPLES, Env:RTS_RENDERED_BATTLE_VISUAL_CAPTURE -ErrorAction SilentlyContinue

# Choose menu:
& (Join-Path $runtime 'Run_GeneralsGameCode_Profile.cmd') -win -nologo -xres 1920 -yres 1080 -runAnimatedMenuBenchmark -renderer d3d11

# Or choose battle, using a fresh profile and timing directory:
& (Join-Path $runtime 'Run_GeneralsGameCode_Profile.cmd') -win -nologo -xres 1920 -yres 1080 -runRenderedBattleBenchmark 637808953 -renderer d3d11
```

The default offscreen run uses dummy audio. For a separate x64 Zero Hour timing run with native audio, set `$env:GGC_BENCHMARK_OFFSCREEN_MIX = '1'` before launching. The game sets its own XAudio2 mastering voice to zero before it creates sources. Leave system volume and in-game audio settings unchanged. A working audio device and audible game content in the test profile are required. This mode rejects `-noaudio` and image capture.

Require exit code zero and retain `OffscreenAudio-<PID>.csv` from the isolated profile. Each muted mastering voice must close, at least one voice must start and accept nonempty buffers, and the failure flag must be zero. The `measured_playbacks` field counts source buffer start callbacks between the scenario measurement markers and must be positive. Other counters cover the process lifetime. Compare only runs using the same audio mode. Offscreen runs still lack window presentation timing.

Use `launcher.lcf` for the game executable and pass the benchmark options once. Offscreen mode requires the explicit `-win`, `-nologo`, D3D11, and 1920×1080 arguments and exactly one benchmark mode. For battle, leave `RTS_RENDERED_BATTLE_PROFILE` unset for the legacy fixture or use one exact profile from the table below. Use the designated arena map for `mechanized_512`. The menu has a 20-second warmup and 30-second measurement after shell readiness. Battle uses 150 warmup and 450 measured logic advances. Both write QPC phase markers.

Use the x64 Zero Hour product launcher and its generated single-line `RUN` configuration. The launcher runs the adjacent game with the generated defaults followed by your arguments. In offscreen mode it skips interactive patch handling and returns the game exit code. An invalid configuration or launch request exits with code 2. A process creation or wait failure exits with code 3. Check the child identity and result as well, since a game can return the same codes. Keep the options to 19 space-separated tokens in printable ASCII and the full argument string, including the generated defaults, to 255 bytes. If you use a controller, give it a timeout and suppress Windows startup feedback when starting the launcher.

Each visible pointer request must issue a polygon or model draw, including during loading and warmup. The first missed draw logs `GGC_OFFSCREEN_BENCHMARK_FAIL reason=cursor_draw` and the game exits with a failure after shutdown. Check the game exit even if the timing report passes. The idle shell may keep the cursor hidden throughout the run.

At shutdown, check `RenderCursor-<pid>.csv` in the isolated profile for `visible_cursor_passes = polygon_draws + model_draws`. A mapped image needs a usable texture. Without a mapped image, the polygon path supports a standalone single-frame, single-direction texture. The counts measure draw calls and cannot establish pixel or animation parity.

Record the game process ID and exit code. While the game runs, use a second PowerShell window to retain its process handle and wait for exit.

```powershell
$game = Get-Process -Name generalszh -ErrorAction Stop
$null = $game.Handle
$game.WaitForExit()
$game | Select-Object Id, ExitCode
```

Named, isolated x64 D3D11 battle windows ignore mouse buttons and wheel input. This prevents accidental player commands and zoom changes when a background window receives input. Cursor rendering, mouse motion and window close handling stay active. Keep the whole replay and verify its command stream against the reference. Exclude runs with unexpected player commands even if the final checksum matches. Camera records can repeat between logic updates.

After exit code 0, retain the published `offscreen-frame-timing-*.csv` from the timing directory and the matching native phase and frame integrity files from the isolated profile. The menu samples the warmup and measurement markers at the transition and flushes both rows with the stop marker. A write or close failure invalidates the run. The menu writes `AnimatedMenuBenchmark-markers-<PID>.csv`, the battle writes `RenderedBattleDiagnostic-<PID>-<nonce>.txt`, and both write `RenderFrameIntegrity-<PID>.csv`. Keep the original filenames and process-exit evidence. Analyze from the repository root. By default the analyzer looks for the integrity receipt beside the phase file.

```powershell
python -B tools/rendering-benchmark/analyze_offscreen.py TIMING_CSV PHASE_LOG

# If the integrity receipt has been relocated:
python -B tools/rendering-benchmark/analyze_offscreen.py TIMING_CSV PHASE_LOG --integrity-csv INTEGRITY_CSV
```

The required integrity receipt must match the phase and timing process ID and declare `mode=offscreen`. Its `requested`, `submitted`, `terminal`, and `successful` counts must agree with one another and with the full timing capture's submitted-frame count. `failed_begins` must be zero. Whole-run totals include warmup, measurement, and shutdown. A missing, malformed, mismatched, or failed receipt invalidates the run.

The analyzer identifies menu or battle by the original native marker filename, validates its phase markers and selects the complete measured QPC interval. It independently counts `submission` and `gpu_completion_observation` timestamps in `[begin_qpc, stop_qpc)`. For each stream it reports rate, leading and trailing gaps, maximum internal gap, nearest-rank `interframe_gap_p50_ms`, `interframe_gap_p95_ms`, and `interframe_gap_p99_ms`, plus `interframe_gaps_over_100ms` and `interframe_gaps_over_250ms`. These counts use strictly greater thresholds. The original pacing gate remains: an empty stream or any leading, trailing, or internal gap over 500 ms invalidates pacing.

The animated menu checks logic advances during warmup, measurement and the full capture. Each interval starts at the actual observation and ends at the scheduled deadline. Logic consumes the previous timer sample, so a late end marker cannot buy extra steps. The 30 Hz ceiling allows three steps for accumulator carry, a pending sample and a sample crossing the start, plus 0.01 step for floating-point rounding over at most 32,768 frames. With on-time markers the limits are 603, 903 and 1,503 advances respectively. Both phases must advance. Stalls can reduce the count, so compare logic rates before attributing a throughput change to the renderer. FPS still uses the scheduled interval.

For battles, elapsed times from the performance counter and the 32-bit millisecond ticks must agree within 100 ms across all three phase pairs. The allowance covers tick quantization and work between clock reads. Both clocks must also allow time for 150 warmup and 450 measured steps at 30 Hz. The minimums are 4.9 seconds for warmup, 14.9 seconds for measurement and 19.9 seconds in total. Each includes 100 ms of tolerance for the update crossing a marker, the accumulated partial step and clock precision. Stalls may lengthen either phase. The battle requests shutdown at the stop marker. A submission more than 500 ms after that marker also invalidates pacing. The menu keeps rendering after measurement, so this last check applies only to battles. These bounds cannot detect every uniform shift of the clocks. Keep the original marker and timing files together with their hashes.

JSON reports `pacing_valid` and `pacing_issues` separately from `frame_integrity`, which contains its own `valid`, `issues`, and `receipt`. Overall `valid` requires both to pass. A complete receipt can accompany a pacing stall. When the phase and timing files are structurally readable, pacing metrics can remain available to diagnose an invalid integrity receipt or pacing failure. Exit code `0` indicates valid timing and frame integrity for this run. Exit code `1` indicates invalid evidence. Exit code `2` indicates command-line misuse. Check the game's exit code and native failure output independently. The JSON scope is `timing_and_frame_integrity_only`.

Keep `analyze_r1.py` beside `analyze_offscreen.py` for shared battle contracts. Offscreen analysis checks the fixed seed, map markers and eight player rosters for the legacy 512-unit fixture or the declared named profile. The `phase.workload` fields describe recorded markers. Fortress map CRC and size must agree between preflight and staging. The Mechanized Arena also requires its fixed CRC, size and layout.

Before comparing runs, independently verify the requested profile, effective graphics settings including 8× MSAA, graphics card identity, visual output, replay CRCs, controller records and process exits. Offscreen `valid` provides no comparison or graphics qualification.

The CPU submission timestamp is taken immediately before ending and flushing a D3D11 event query. The completion timestamp records when the render owner observes that query finish, which can lag the GPU event. The offscreen CSV defines both event streams even when legacy battle markers carry `fps_source=present_trace`. Native Present timings belong to the separate `analyze_r1.py` workflow below.

For a separate visual diagnostic, use fresh profile and timing directories and the same launcher command. To capture by one-based offscreen submission ordinal, set `GGC_BENCHMARK_OFFSCREEN_CAPTURE=1`, set `GGC_BENCHMARK_OFFSCREEN_CAPTURE_FRAME` to a positive ordinal, and leave `GGC_BENCHMARK_OFFSCREEN_CAPTURE_LOGIC` unset. The readback writes `offscreen-frame-<PID>-<ordinal>.bmp` in the timing directory for visual inspection.

For a battle-only diagnostic selected by simulation tick instead, use the same isolated setup and set the three capture variables before running the battle command above:

```powershell
$env:GGC_BENCHMARK_OFFSCREEN_CAPTURE = '1'
$env:GGC_BENCHMARK_OFFSCREEN_CAPTURE_LOGIC = '1'
$env:GGC_BENCHMARK_OFFSCREEN_CAPTURE_FRAME = '425'
```

Here `425` selects the first submitted render frame at that positive simulation tick. The screenshot is `offscreen-frame-<PID>-425.bmp` in the timing directory. These captures are separate visual runs and do not publish numeric timing CSV. For a numerical run, unset all three capture variables as shown in the setup above.

For the synthetic offscreen analyzer suite, change into `tools/rendering-benchmark` and run:

```powershell
python -B -m unittest -v test_analyze_offscreen.py
```

## Evidence and qualification

A run requires the controller's `ready.json` and normal `exit.json`, one published `profile/RenderedBattleDiagnostic-*.txt`, one published `present/present-frame-timing-*.csv`, and `window-observations.json`. The analyzer checks process and executable hashes, ready/exit identities, source snapshot, Present owner and footer counts, the legacy 512-unit roster or one enumerated R2 profile, fixed seed/map/camera, and the exact 150-frame warmup plus 450-frame measured QPC phase. BEGIN and START must both report the literal seed `637808953`, matching the single canonical decimal seed immediately after `-runRenderedBattleBenchmark` in ready.arguments. Duplicate fixture options, a seed elsewhere in the arguments, and malformed seed text reject. Map admission is profile-bound. `mechanized_512` requires BEGIN `map=R2_Mechanized_Arena`, START the quoted native relative path `Maps\R2 Mechanized Arena\R2 Mechanized Arena.map` (slash direction and path case may normalize), and preflight `map_crc=B5AAEB44` with `map_size=3021429`. Its layout marker must declare map contract `ggc.r2.rendered-battle.map.mechanized-512.r2-arena.v1` and workload contract `ggc.r2.rendered-battle.workload.mechanized-512.rect16x4.r2-arena.v4`. The other five named R2 profiles and the legacy/default benchmark retain BEGIN `Fortress_Avalanche` and START the `Fortress_Avalanche` token or native relative path `Maps\Fortress Avalanche\Fortress Avalanche.map`; their existing CRC/size presence and comparison behavior is unchanged. Unrelated paths, absolute paths, and cross-profile maps reject. The R2 Mechanized Arena payload SHA-256 and `MapsZH.big` SHA-256 are expected stock-asset contract metadata, not hashes observed from runtime markers. Ordinary AI remains on Twilight, and the standard rendered diagnostic remains on Fortress Avalanche. The eight slots must also use the native America/China/GLA/America sequence repeated, each with the exact emitted four-template mix and counts `8,8,24,24`: AmericaTankCrusader, AmericaVehicleHumvee, AmericaInfantryRanger, AmericaInfantryMissileDefender; ChinaTankBattleMaster, ChinaTankGattling, ChinaInfantryRedguard, ChinaInfantryTankHunter; or GLATankScorpion, GLAVehicleTechnical, GLAInfantryRebel, GLAInfantryTunnelDefender. Different names, counts, order, or faction mixes reject even if every replicate agrees. Object IDs retain the existing uniqueness check and are excluded from template-mix comparison. Integer receipt values must be JSON integers (booleans and all JSON floats, including integral-looking `0.0`, are rejected); game and launcher PID/parent PID values in both ready and exit must also be positive; integer CSV values must be canonical base-10 strings without whitespace, signs on positive values, or leading zeroes. Real-valued measurements use separate finite-number checks. The four sparse state records must be present at frames 151, 301, 451, and 601; counts must be nonnegative integers, health and position sums finite, and every sample must explicitly report `camera=combat`.

Only successful S_OK Present completions with valid monotonic QPC ticks contribute to FPS. The analyzer uses the exact measurement interval, reports per-run and per-replicate descriptive FPS, standard deviation and completion-gap tails, and applies the existing edge, stall, failed-Present, dropped/invalid-clock/export, and pending-export checks. Window observations must cover the measurement edges and show a visible, non-iconic game window. Each recorded observation must last at most 250 ms, and intervals must be ordered, nonoverlapping, and have distinct increasing start ticks. At least two observations must overlap the measurement phase. Start-to-start cadence and measurement-edge gaps retain the existing 1.5-second maximum. A single phase-spanning observation, overlapping/duplicated records, or stalled window reads cannot substitute for repeated samples. These checks bound sampled evidence; they do not establish continuous visibility or foreground state between samples. Older captures violating these bounds are incompatible and must not be repaired by rewriting observations.

A run with mixed foreground/background observations can be analyzed individually, but it cannot qualify for comparison. Every comparison run must be uniformly foreground or uniformly background, and all runs must use the same mode. Comparison paths are canonical Windows paths, unique case-insensitively within and across groups. Duplicate baseline paths, duplicate candidate paths, or any baseline/candidate overlap reject comparison. Existing Present-owner/QPC duplicate checks remain in force.

Replicates must match the existing evidence contract, including telemetry mode, a valid matching controller SHA-256 on every compared run, source and test Options.ini hashes, requested settings, declared and captured affinity, launcher configuration, resolution, swap interval, seed, map, camera, roster, and exact measured fixture-state samples. For every run, the analyzer resolves the receipt's launcher configuration path and verifies it is that runtime's actual `launcher.lcf`, then checks its raw SHA-256 and parsed command against the receipt. The absolute path remains in per-run provenance; comparisons match the verified configuration's SHA-256, command content, and any other semantic fields while excluding only the run-specific path. Each replicate group must have a consistent source snapshot and executable identity. The parser validates executable bytes against controller receipts, but it does not reconcile source commit/snapshot claims with a root build manifest.

## Named R2 profile contract table

The default remains the original 512-unit fixture and emits its original marker shape. The process reads `RTS_RENDERED_BATTLE_PROFILE` only when `-runRenderedBattleBenchmark` is present. Leave the variable unset to select the legacy case. The six exact values below select R2 profiles; every other value is rejected for a benchmark launch and ignored for ordinary/menu startup. The profile marker uses schema `ggc.r2.rendered-battle-profile.v1`, and every explicit profile repeats its profile and phase identity in its roster and phase markers. The shared phase contract is `ggc.r2.rendered-battle.phase.normal30hz-150-450-1080p.v1`.

Named R2 profiles have a bounded 180-second fixture wall budget so slower machines can complete all 600 simulation advances at maximum graphics. The 150 warm-up and 450 measured advances, 30 Hz logic target, uncapped rendering, and acceptance requirements remain unchanged. The legacy default benchmark retains its 45-second budget; visual capture and the ordinary diagnostic retain their 120-second budgets. A wall-limit exit is still an incomplete measurement and must never be counted as acceptance.

For named R2 windowed runs, the Present analyzer checks the same elapsed times as the offscreen battle analyzer. The performance counter and 32-bit millisecond ticks must agree within 100 ms for warmup, measurement and the full run. Both clocks must show at least 4.9, 14.9 and 19.9 seconds respectively. The full tick interval must stay below 180 seconds, including when the tick counter wraps. Legacy windowed reports keep their existing checks.

Named R2 runs also reconcile the four measured samples with the phase boundaries, including sample ticks when recorded. Team and attack counts must fit the staged roster. The stop marker must count attacking samples and samples below the initial measured live count.

For named R2 runs, preserve the native `RenderFrameIntegrity-<PID>.csv` in the profile. When present, the analyzer requires one matching windowed receipt, no failed frame begins and successful completion of every Present call across the entire export, including frames outside measurement. The report records `identity.frame_integrity.status` as `verified` on success. Older named builds predate this receipt. The v1 controller cannot distinguish them from a newer capture with a removed file, so an absent receipt yields `coverage_unknown` and cannot establish frame integrity.

Template indices are fixed per faction: `0=tank`, `1=vehicle`, `2=infantry-A`, `3=infantry-B`. Slots retain the America, China, GLA, America sequence repeated; slots 0–3 are team 0 and slots 4–7 are team 1. Per-slot `templates=` markers name all four faction-specific templates and their exact counts, including zeroes. `unit_type_sequence=` records the ordered type index for each created unit, so order is part of the frozen roster identity.

| Profile ID | Total units | Per-slot counts `0,1,2,3` | Ordered unit-type sequence per slot | Roster contract |
|---|---:|---|---|---|
| `combined_arms_256` | 256 | `4,4,12,12` | `0×4, 1×4, 2×12, 3×12` | `ggc.r2.rendered-battle.roster.combined-arms-256.v1` |
| `combined_arms_512` | 512 | `8,8,24,24` | `0123` repeated 8 times, then `23` repeated 16 times (legacy creation order) | `ggc.r2.rendered-battle.roster.combined-arms-512.v1` |
| `mechanized_256` | 256 | `16,16,0,0` | `0×16, 1×16` | `ggc.r2.rendered-battle.roster.mechanized-256.v1` |
| `mechanized_512` | 512 | `32,32,0,0` | `0×32, 1×32` | `ggc.r2.rendered-battle.roster.mechanized-512.v1` |
| `infantry_line_256` | 256 | `0,0,16,16` | `2×16, 3×16` | `ggc.r2.rendered-battle.roster.infantry-line-256.v1` |
| `infantry_line_512` | 512 | `0,0,32,32` | `2×32, 3×32` | `ggc.r2.rendered-battle.roster.infantry-line-512.v1` |

The faction-specific templates are America: `AmericaTankCrusader`, `AmericaVehicleHumvee`, `AmericaInfantryRanger`, `AmericaInfantryMissileDefender`; China: `ChinaTankBattleMaster`, `ChinaTankGattling`, `ChinaInfantryRedguard`, `ChinaInfantryTankHunter`; and GLA: `GLATankScorpion`, `GLAVehicleTechnical`, `GLAInfantryRebel`, `GLAInfantryTunnelDefender`. The analyzer rejects unknown, incomplete, contradictory, or mismatched profile, roster, density, sequence, and phase identities. Replicate comparison requires the same complete profile contract across every run; the explicitly named `combined_arms_512` case cannot be mixed with the legacy default, even though their unit mix is the same.

When the R2 candidate defines `RTS_RENDERER_RIGID_INSTANCING_METRICS`, an explicitly named profile appends two optional snapshots to the existing `warmup_begin` and `measurement_stop` phase records. Each snapshot carries schema `ggc.r2.rendered-battle-rigid-draw-metrics.v1`, its matching logic frame, the API status, and seven cumulative native renderer counters. The analyzer accepts only a complete pair with exact fields and matching phase frames. Its `warmup_plus_measurement_delta` spans from the `warmup_begin` snapshot through `measurement_stop` (the full 150-frame warm-up plus 450 measured frames, 600 logic-frame advances). `counter_delta_scope` publishes both snapshot frame numbers and that full-span scope; this is not a measured-only delta or the Present/FPS interval.

These are renderer admission and route-attempt counters, not proof of GPU execution or completion. `captured_draws` counts draws accepted into a pending rigid batch; `instanced_batches` and `instanced_instances` count instanced calls that returned success; `singleton_ordinary` counts single-item batches sent through the ordinary route; `unsupported_fallbacks` counts instanced calls that returned unsupported; `ordinary_fallback_draws` counts ordinary fallback submissions attempted for those multi-item batches; and `rejected_draws` counts enabled capture requests rejected by eligibility checks. Even a successful instanced API return records route admission, not GPU completion. The analyzer exposes these values only under `render_admission_metrics`, separately from workload identity, FPS qualification, and GPU completion evidence. R1 control captures without this compile-time capability remain valid without the optional fields. The legacy default keeps its original marker shape; metrics add no per-frame polling or separate report records.

## Shadow multipage capture

Future captures must publish `ggc.shadow-upload-experiment.v2` in both ready and exit receipts. It retains every v1 field and adds `multipage_arena`, exactly `default` or `disabled`, and `RTS_SHADOW_MULTIPAGE_ARENA` to the exact `environment_values` object. The four required environment entries are `RTS_SHADOW_UPLOAD_REUSE`, `RTS_SHADOW_UPLOAD_ARENA`, `RTS_SHADOW_STREAM_REUSE_DIAGNOSTICS_DIR`, and `RTS_SHADOW_MULTIPAGE_ARENA`. The multipage entry must be JSON null for `default` (capture an absent variable) or string `"0"` for `disabled`. Missing, extra, or mismatched entries reject the receipt. Duplicate JSON keys also reject receipts. Ready and exit must agree exactly. With the upload arena enabled, the native x64 build uses eight pages by default and exactly `0` selects one page. The shadow debug paths use one page. The analyzer records the request. Verify effective capacity against the source and binary used for each capture.

Original v1 receipts omit multipage capture. Individual analysis retains `identity.shadow_multipage_arena: "unknown"` without silently assuming a default. Every comparison requires a known, matching `default` or `disabled` request across all runs, even when all omitted values would otherwise match. No source hash or unsupported-build exemption substitutes for captured evidence.

An existing v1 run may optionally supply its original `ggc.shadow-multipage-environment-proof.v1` file without changing ready/exit receipts. Use an explicit path; the analyzer never discovers or creates proofs automatically:

```powershell
python tools/rendering-benchmark/analyze_r1.py analyze RUN_DIRECTORY --multipage-proof ORIGINAL_PROOF
python tools/rendering-benchmark/analyze_r1.py compare --baseline BASELINE_A BASELINE_B --candidate CANDIDATE_A CANDIDATE_B --multipage-proof BASELINE_A PROOF_A --multipage-proof BASELINE_B PROOF_B --multipage-proof CANDIDATE_A PROOF_C --multipage-proof CANDIDATE_B PROOF_D
```

The proof must bind the canonical absolute run path, fresh shell PID to the launcher's recorded parent PID, controller SHA-256, expected executable SHA-256, and source snapshot SHA-256. It must identify `RTS_SHADOW_MULTIPAGE_ARENA`, declare `effective_request: "default"`, set `verified_process_environment_absent` exactly true, and provide a nonnegative JSON integer `inherited_entries_removed`. Its timezone-aware ISO `created_utc` must strictly precede the launcher's `started_utc` and be no later than ready's `created_utc` when present. Timestamps preserve up to seven fractional digits. Missing/malformed fields, invalid bindings, duplicate keys, unreadable proofs, or inconsistent timestamps reject supplied evidence. An analyze command accepts at most one proof option; repeated options reject before run analysis, even when they name the same proof. Compare proof bindings must name a listed run exactly once. The original proof schema supports only absent/default requests and only v1 receipts; it cannot certify a disabled request or replace v2 capture.

Output preserves the original proof path and raw SHA-256 in `identity.shadow_multipage_evidence`. Comparison matches the normalized request, allowing v1 plus a valid original proof to compare with v2 default capture when all other semantic settings match. Proof provenance remains in each run's output. Proofs are operator evidence, not cryptographic authentication of their author or an independent observation of the game's inherited environment. Preserve the immutable original proof and its capture provenance; a retrospective assertion cannot establish that it existed before launch. The parser checks recorded time and identity consistency, and does not independently authenticate creation time, source/build capability, actual page count, or unchanged environment between parent observation and game start.

Legacy per-run analysis may retain a missing controller hash in minimalPresent/detailed mode, but comparison rejects every missing or malformed controller hash, including groups where all hashes are absent. Hash comparison is case-insensitive. When ready/exit supply an optional `controller_script_path`, they must agree on that absolute path, and the parser verifies the regular, nonsymlink controller artifact bytes against `controller_script_sha256`; missing or changed artifacts reject. The path is retained as run provenance, while comparisons match the verified hash rather than run-specific paths. Without that path, the controller hash remains a recorded identity claim; it does not independently prove which controller artifact executed. Preserve new capture provenance rather than adding unsupported legacy exceptions.

## Operator exclusion marker

A `qualification-exclusion.json` file at a run's root is a hard exclusion. A valid marker is a JSON object with schema `ggc.performance-exclusion.v1`, `excluded` exactly `true`, and a nonempty string `reason`. Duplicate JSON keys are invalid. For a valid marker, the analyzer preserves the reason in its rejection. An unreadable or malformed marker, wrong schema, false or invalid `excluded` value, or missing/invalid reason also rejects the run; a present invalid marker is never treated as absent. Per-run analysis rejects it, and a comparison containing that run has `data_comparable: false`.

## Graphics-quality limits

Visual inspection runs are ineligible for numerical analysis. The opt-in test-support mode `RTS_RENDERED_BATTLE_VISUAL_CAPTURE=1` emits `RENDERED_BATTLE_VISUAL_CAPTURE_ONLY numerical_eligible=0 wall_cap_ms=120000` into the native diagnostic and extends its wall cap to 120,000 ms. The analyzer rejects any diagnostic containing `RENDERED_BATTLE_VISUAL_CAPTURE_ONLY`, irrespective of marker fields, position, or completed measurement phases, before opening Present or GPU timing CSV files. Comparison returns a rejection without numerical summaries for such a run. Keep visual evidence separate from numerical benchmark evidence.

The separate opt-in `RTS_RENDERED_BATTLE_BACKGROUND_STARTUP=1` support mode leaves the default 150-frame warmup and 450-frame measurement contract unchanged. The analyzer has no source snapshot or executable hash allowlist that blocks a control and candidate built with the same support patch. Each run must still satisfy all captured identity, workload, window, and original parent environment proof checks, and each replicate group must retain one consistent build identity. Changed binaries or snapshots require matching newly captured evidence; old proofs cannot certify them. This parser does not independently verify the startup support mode or bind a binary to a source/build manifest.

The `ready.json` settings are controller-declared requests, including 8x MSAA and 16x anisotropic filtering. In `minimalPresent` mode, the Present CSV provides observed dimensions such as 1920x1080, but effective adapter and MSAA state are not measured; effective anisotropic filtering is not measured by this analyzer. A minimalPresent comparison therefore establishes only descriptive timing-data comparability under matched requested settings and observed Present dimensions.

In `presentGpu` mode, the analyzer requires the published GPU CSV, reconciles its footer, joins GPU rows to Present rows, and checks sampled effective dimensions, MSAA, resolve state, and adapter identity. This is bounded sampled evidence. It is not full-phase proof of graphics quality or an FPS acceptance decision. The analyzer does not measure CPU phase cost, display scanout, physical window geometry, visual correctness, or statistical significance.

## Comparison output meaning

Comparison JSON exposes `data_comparable`. The legacy `accepted` field remains as a deprecated alias with the same value. Every comparison sets `stage_accepted` to `false` and `stage_status` to `not_evaluated`; this analyzer does not implement the separate stage gate. A zero exit status from `compare` means only that evidence passed the data-comparability checks; a zero exit status from `analyze` means the run is qualified under run-level analyzer checks. Neither result establishes stage acceptance. The reported FPS delta, replicate standard deviation, and completion-gap tails are descriptive statistics; comparability alone never establishes an FPS gain.

## Capture provenance and portability

The parser tests and package layout are portable, but captured runs retain their original Windows absolute-path provenance. Receipts refer to exact game and launcher binaries at their captured paths, and analysis verifies current files against recorded hashes and settings such as the profile's Options.ini. Preserve each executable as an immutable binary with its original absolute path and SHA-256. A receipt folder alone is insufficient for replaying analysis elsewhere; do not rewrite receipt paths to make a run appear portable. This analyzer does not bind captured binaries to a source commit or build manifest. The controller, game, window helper, and captured evidence producers are not included in this package.

## R2 Mechanized Arena identity

The `mechanized_512` profile requires layout contract `ggc.r2.rendered-battle.layout.mechanized-512.rect16x4.v2`, layout schema 2, placement schema 9, search schema `mechanized512_rect16x4_refined10_mapwide100x104_local9_mrv_v9`, and the existing rect16x4 geometry. The ME512 map contract is `ggc.r2.rendered-battle.map.mechanized-512.r2-arena.v1`. The workload contract is `ggc.r2.rendered-battle.workload.mechanized-512.rect16x4.r2-arena.v4`.

The analyzer requires BEGIN `map=R2_Mechanized_Arena`, START the relative path `Maps\R2 Mechanized Arena\R2 Mechanized Arena.map`, and the fixed preflight marker values CRC `B5AAEB44` and size `3021429`. It records expected fixture map payload SHA-256 `D2A2FD87763C92BECA4CB081BC6DF57EF5918CB63626452C70CBC8BE6DB8444A` and `MapsZH.big` SHA-256 `63474BA13A64E098B74EA4C509686E0353EC08D41C83AF01EC6559D2208DD528` as expected metadata; those hashes are not observed from runtime markers. The analyzer validates the recorded marker identity and does not hash runtime map bytes.

The map gate remains specific to ME512. The other five named R2 profiles and legacy/default retain their existing Fortress BEGIN/START and CRC/size behavior. Seed, roster and unit order, geometry and placement/search versions, phase and Present/GPU failure gates, and comparison identity checks remain unchanged. The parser does not add a general map override or relax acceptance.

The analyzer rejects the older Iron Dragon map and workload identifiers. Validate placement, combat activity, and the full roster in fresh, matched captures before comparing performance.

## Parser tests

Run both suites from `tools/rendering-benchmark/`. Synthetic tests cover input validation and comparisons. Game performance and frame integrity require runtime evidence.

```powershell
python -B -m unittest -v test_analyze_r1.py test_analyze_offscreen.py
```
