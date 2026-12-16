"""Synthetic checks for portable offscreen evidence; no game is launched."""
import csv
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import analyze_offscreen as analyzer

TIMING_HEADER = ("row_type,owner_session,process_id,owner_thread_id,owner_start_qpc,device_epoch,"
                 "backend_frame_ordinal,completion_ordinal,submit_qpc,completion_qpc,"
                 "cpu_qpc_frequency,completion_hresult,width,height,status,count").split(",")
MENU_HEADER = ("row_type,process_id,title,marker_qpc,observed_qpc,qpc_frequency,logic_frame,game_mode,"
               "shell_active,main_menu_visible,shell_map_hex,shell_map_crc,requested_cap_fps,"
               "preference_cap_enabled,limiter_enabled,actual_cap_enabled,effective_cap_fps,"
               "effective_cap_raw,logic_scaling_enabled,logic_limit_fps,actual_logic_fps,time_multiplier,"
               "time_fast,tivo_fast,paused,time_frozen,game_halted,replay,headless,windowed,renderer,"
               "width,height,terrain_lod,dynamic_lod").split(",")
INTEGRITY_HEADER = "pid,mode,requested,submitted,failed_begins,terminal,successful".split(",")
PID = 42
FREQUENCY = 1000
BEGIN, STOP = 21000, 51000


def timing_rows(pairs=None):
    # The first measured completion was submitted before the phase. The row
    # at STOP is excluded. One interval overlaps the next submission.
    if pairs is None:
        pairs = [(20750, 20760), (20990, 21000)]
        pairs += [(t, t + 10) for t in range(BEGIN, STOP, 250)]
        pairs += [(STOP, STOP + 10)]
    rows = []
    for ordinal, (start, end) in enumerate(pairs, 1):
        rows.append(dict(row_type="offscreen_complete", owner_session=1, process_id=PID,
                         owner_thread_id=9, owner_start_qpc=50, device_epoch=1,
                         backend_frame_ordinal=ordinal, completion_ordinal=ordinal,
                         submit_qpc=start, completion_qpc=end, cpu_qpc_frequency=FREQUENCY,
                         completion_hresult=0, width=1920, height=1080, status="s_ok", count=""))
    rows += summary_rows(len(pairs))
    return rows


def summary_rows(count):
    values = dict(capacity=32768, calls=count, retained=count, dropped=0, s_ok=count,
                  positive=0, failed=0, invalid_clocks=0, io_failures=0, export_end=count)
    rows = []
    for name, value in values.items():
        row = dict.fromkeys(TIMING_HEADER, "")
        row.update(row_type="summary", owner_session=1, process_id=PID,
                   owner_thread_id=9, owner_start_qpc=50, status=name, count=value)
        rows.append(row)
    return rows


def write_csv(path, header, rows):
    with path.open("w", encoding="utf-8", newline="") as file:
        writer = csv.DictWriter(file, fieldnames=header, lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


def write_integrity(path, count, **overrides):
    # Native WinMain opens the receipt as a Windows text stream.
    row = dict(pid=PID, mode="offscreen", requested=count, submitted=count,
               failed_begins=0, terminal=count, successful=count)
    row.update(overrides)
    with path.open("w", encoding="utf-8", newline="") as file:
        writer = csv.DictWriter(file, fieldnames=INTEGRITY_HEADER, lineterminator="\r\n")
        writer.writeheader()
        writer.writerow(row)


def battle_sample(frame, elapsed, alive, attacking=10):
    return (f"RENDERED_BATTLE_DIAGNOSTIC_SAMPLE frame={frame} tick={elapsed + 1} elapsed_ms={elapsed} "
            f"alive0={alive} alive1={alive} health0=10.000 health1=10.000 "
            f"position_sum0=20.000 position_sum1=20.000 attacking={attacking} camera=combat\n")


def battle_phases(profile=None, *, warmup_ms=5000, measured_ms=30000):
    stop_ms = warmup_ms + measured_ms
    lines = [
        "RENDERED_BATTLE_BENCHMARK_PHASE phase=warmup_begin frame=1 tick=1 qpc=16000 qpc_frequency=1000 warmup_frames=150 measure_frames=450 logic_target_hz=30 render_pacing=uncapped resolution=1920x1080 windowed=1 fps_source=present_trace\n",
        "RENDERED_BATTLE_DIAGNOSTIC_STAGED seed=637808953 frame=1 tick=1 created=512 camera=(0.0,0.0,0.0) yaw=default pitch=default zoom=1 scripted_camera=stopped camera_lock=none local_reveal_radius=700 frame_cap=600 wall_cap_ms=45000 map_crc=12345678 map_size=1000\n",
        battle_sample(1, 0, 256, attacking=0),
        "RENDERED_BATTLE_BENCHMARK_PHASE phase=measurement_begin frame=151 "
        f"tick={warmup_ms + 1} qpc={16000 + warmup_ms} qpc_frequency=1000 alive0=256 alive1=256 attacking=10\n",
        battle_sample(151, warmup_ms, 256),
        battle_sample(301, warmup_ms + measured_ms // 3, 250),
        battle_sample(451, warmup_ms + 2 * measured_ms // 3, 250),
        battle_sample(601, stop_ms, 250),
        "RENDERED_BATTLE_BENCHMARK_PHASE phase=measurement_stop frame=601 "
        f"tick={stop_ms + 1} qpc={16000 + stop_ms} qpc_frequency=1000 complete=1 "
        "warmup_frames=150 requested_measure_frames=450 actual_measure_frames=450 "
        "measured_attack_samples=4 measured_loss_samples=3 alive0=250 alive1=250 attacking=10 fps_source=present_trace\n",
        f"RENDERED_BATTLE_DIAGNOSTIC_STOP reason=frame_cap frame=601 tick={stop_ms + 1} alive0=250 alive1=250\n",
        "RENDERED_BATTLE_DIAGNOSTIC_COMPLETE seed=637808953 reason=frame_cap created=512 end_frame=601 attack_samples=4 loss_samples=3 executable_sha256=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa engine_exit_code=0 diagnostic_exit_code=0 terminal_sample=fresh_cap_sample acceptance=not_ai_or_replay heavy_conflict=requires_sample_review\n",
    ]
    if profile:
        contract = "ggc.r2.rendered-battle.phase.normal30hz-150-450-1080p.v1"
        units = int(profile.rsplit("_", 1)[1]) // 8
        roster = "ggc.r2.rendered-battle.roster." + profile.replace("_", "-") + ".v1"
        lines.insert(0, "RENDERED_BATTLE_BENCHMARK_PROFILE "
                     f"schema=ggc.r2.rendered-battle-profile.v1 id={profile} "
                     f"roster_contract={roster} phase_contract={contract} "
                     f"units_per_player={units} total_units={units * 8}\n")
        for index, line in enumerate(lines):
            line = line.replace("wall_cap_ms=45000", "wall_cap_ms=180000")
            if profile == "mechanized_512":
                line = line.replace("local_reveal_radius=700", "local_reveal_radius=850")
            if units == 32:
                line = line.replace("created=512", "created=256")
                for side in ("alive0", "alive1"):
                    line = line.replace(side + "=256", side + "=128").replace(side + "=250", side + "=125")
            lines[index] = line
            if line.startswith("RENDERED_BATTLE_BENCHMARK_PHASE "):
                lines[index] = line.rstrip("\n") + f" profile_id={profile} phase_contract={contract}\n"
    if profile == "mechanized_512":
        lines = [line.replace("map_crc=12345678 map_size=1000", "map_crc=B5AAEB44 map_size=3021429")
                 for line in lines]
    return lines


def battle_phases_with_tick_origin(origin):
    lines = battle_phases()
    for tick in (35001, 25001, 15001, 5001, 1):
        old, new = f"tick={tick} ", f"tick={(origin + tick - 1) & 0xffffffff} "
        lines = [line.replace(old, new) for line in lines]
    return lines


def battle_lines(profile=None, phases=None):
    phases = battle_phases(profile) if phases is None else list(phases)
    arena = profile == "mechanized_512"
    token = "R2_Mechanized_Arena" if arena else "Fortress_Avalanche"
    name = token.replace("_", " ")
    lines = [f"RENDERED_BATTLE_DIAGNOSTIC_BEGIN seed=637808953 map={token}\n"]
    if phases and phases[0].startswith("RENDERED_BATTLE_BENCHMARK_PROFILE "):
        lines.append(phases.pop(0))
    lines.append(f'RENDERED_BATTLE_DIAGNOSTIC_START seed=637808953 map="Maps\\{name}\\{name}.map" '
                 "expected_players=8 expected_ai=7 expected_teams=4v4 pacing=render_uncapped_logic30\n")
    contract = analyzer.r1.R2_PROFILE_CONTRACTS[profile or "combined_arms_512"]
    units = contract["units_per_player"]
    identity = f"profile_id={profile} roster_contract={contract['roster_contract']}"
    preflight = "map_crc=12345678 map_size=1000"
    if arena:
        layout = " ".join(f"{key}={value}" for key, value in analyzer.r1.ME512_LAYOUT_EXPECTED.items())
        lines.append(f"RENDERED_BATTLE_BENCHMARK_LAYOUT {layout}\n")
        preflight = ("map_crc=B5AAEB44 map_size=3021429 placement_schema=9 "
                     "search_schema=mechanized512_rect16x4_refined10_mapwide100x104_local9_mrv_v9 "
                     "grid_inset_x=790 grid_inset_y=322 formation_x=746 formation_y=278 "
                     "height_limit=8 path_diameter_cells=4")
    elif profile:
        preflight += (" placement_schema=6 search_schema=named_profile_geometry_cached_local9_mrv_v6 "
                      "grid_inset_x=503 grid_inset_y=460 formation_x=459 formation_y=416 "
                      "height_limit=8 path_diameter_cells=4")
    if profile:
        preflight += f" local_trials=9 max_valid_units={8 * units}"
        geometry = ("grid_step=42 band_step=148 formation_x=746 formation_y=278" if arena else
                    "grid_step=52 band_step=208 formation_x=459 formation_y=416")
        lines.append("RENDERED_BATTLE_BENCHMARK_GEOMETRY_PASS vehicle_radius=18.028 infantry_radius=10.000 "
                     f"nominal_units={8 * units} nominal_pairs={8 * units * (8 * units - 1) // 2} "
                     f"{geometry} {identity}\n")
    lines.append("RENDERED_BATTLE_DIAGNOSTIC_PREFLIGHT_SUMMARY in_game=1 loading=0 "
                 f"loaded_identity_valid=1 {preflight}\n")
    if profile:
        lines.append(f"RENDERED_BATTLE_BENCHMARK_PLANNER_SUMMARY domain_trials_per_arena={8 * units * 9} {identity}\n")
    factions = ("FactionAmerica", "FactionChina", "FactionGLA", "FactionAmerica")
    for slot in range(8):
        names = analyzer.r1.ROSTER_TEMPLATES[(slot % 4) % 3]
        templates = ",".join(f"{n}:{c}" for n, c in zip(names, contract["template_counts"]))
        ids = ",".join(str(slot * units + i + 1) for i in range(units))
        details = f" {identity} unit_type_sequence={contract['unit_type_sequence']}" if profile else ""
        lines.append(f"RENDERED_BATTLE_DIAGNOSTIC_ROSTER slot={slot} faction={factions[slot % 4]} "
                     f"team={slot // 4} count={units} templates={templates}{details} ids={ids}\n")
    return lines + phases


def write_battle(path, lines=None, *, record_delta=0, byte_delta=0):
    lines = battle_lines() if lines is None else lines
    prefix = "".join(lines).encode("utf-8")
    footer = ("RENDERED_BATTLE_DIAGNOSTIC_REPORT_WRITE status=complete diagnostic_exit_code=0 "
              f"records={len(lines) + record_delta} bytes={len(prefix) + byte_delta} "
              "buffer_failed=0 validation=requires_published_txt_and_matching_process_exit\n")
    path.write_bytes(prefix + footer.encode("utf-8"))


def menu_rows():
    rows = []
    for name, qpc, frame in (("shell_ready", 1000, 1), ("warmup_complete", BEGIN, 601),
                             ("measurement_begin", BEGIN, 601), ("measurement_stop", STOP, 1501)):
        rows.append(dict(row_type=name, process_id=PID, title="zero_hour", marker_qpc=qpc,
                         observed_qpc=qpc, qpc_frequency=FREQUENCY, logic_frame=frame,
                         game_mode=4, shell_active=1, main_menu_visible=1,
                         shell_map_hex="4D6170732F5368656C6C", shell_map_crc=12345,
                         requested_cap_fps=30, preference_cap_enabled=1, limiter_enabled=0,
                         actual_cap_enabled=0, effective_cap_fps=0, effective_cap_raw=1000000,
                         logic_scaling_enabled=1, logic_limit_fps=30, actual_logic_fps=30,
                         time_multiplier=1, time_fast=0, tivo_fast=0, paused=0, time_frozen=0,
                         game_halted=0, replay=0, headless=0, windowed=1, renderer="d3d11",
                         width=1920, height=1080, terrain_lod=3, dynamic_lod=0))
    return rows


class OffscreenAnalyzerTests(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory(prefix="offscreen-analyzer-")
        self.addCleanup(self.scratch.cleanup)
        self.root = Path(self.scratch.name)
        self.timing = self.root / "offscreen-frame-timing-42-9-1-50-0.csv"
        self.battle = self.root / "RenderedBattleDiagnostic-42-run.txt"
        self.menu = self.root / "AnimatedMenuBenchmark-markers-42.csv"
        self.integrity = self.root / "RenderFrameIntegrity-42.csv"
        self.rows = timing_rows()
        self.write_rows(self.rows)
        write_battle(self.battle)
        write_csv(self.menu, MENU_HEADER, menu_rows())

    def analyze(self, phase=None):
        return analyzer.analyze(self.timing, phase or self.battle)

    def write_rows(self, rows):
        write_csv(self.timing, TIMING_HEADER, rows)
        write_integrity(self.integrity, sum(row["row_type"] == "offscreen_complete" for row in rows))

    def assert_bad_rows(self, rows):
        self.write_rows(rows)
        with self.assertRaises(ValueError):
            self.analyze()

    def test_battle_metrics_use_each_timestamp_and_half_open_window(self):
        result = self.analyze()
        self.assertTrue(result["valid"], result.get("issues"))
        self.assertEqual(result["scope"], "timing_and_frame_integrity_only")
        self.assertEqual(result["phase"]["workload"]["seed"], 637808953)
        self.assertEqual(result["phase"]["workload"]["total_units"], 512)
        self.assertEqual(result["phase"]["scene"], "battle")
        self.assertEqual(result["phase"]["begin_qpc"], BEGIN)
        self.assertEqual(result["phase"]["stop_qpc"], STOP)
        self.assertEqual(result["phase"]["duration_seconds"], 30)
        submitted, completed = result["submission"], result["gpu_completion_observation"]
        self.assertEqual(submitted["count"], 120)
        self.assertEqual(completed["count"], 121)
        self.assertAlmostEqual(submitted["frames_per_second"], 4.0)
        self.assertAlmostEqual(completed["frames_per_second"], 121 / 30)
        self.assertEqual(submitted["leading_gap_ms"], 0)
        self.assertEqual(submitted["trailing_gap_ms"], 250)
        self.assertEqual(completed["leading_gap_ms"], 0)
        self.assertEqual(completed["trailing_gap_ms"], 240)
        self.assertEqual(submitted["max_interframe_gap_ms"], 250)
        self.assertEqual(completed["max_interframe_gap_ms"], 250)
        self.assertEqual(submitted["interframe_gaps_over_500ms"], 0)
        self.assertEqual(completed["interframe_gaps_over_500ms"], 0)
        self.assertTrue(result["pacing_valid"])
        self.assertEqual(result["pacing_issues"], [])
        self.assertEqual(result["frame_integrity"], {
            "valid": True, "issues": [],
            "receipt": {"pid": PID, "mode": "offscreen", "requested": 123, "submitted": 123,
                        "failed_begins": 0, "terminal": 123, "successful": 123},
        })
        for summary in (submitted, completed):
            self.assertEqual(summary["interframe_gap_p50_ms"], 250)
            self.assertEqual(summary["interframe_gap_p95_ms"], 250)
            self.assertEqual(summary["interframe_gap_p99_ms"], 250)
            self.assertEqual(summary["interframe_gaps_over_100ms"], 119)
            self.assertEqual(summary["interframe_gaps_over_250ms"], 0)

    def test_menu_phase_and_metrics(self):
        result = self.analyze(self.menu)
        self.assertTrue(result["valid"], result.get("issues"))
        self.assertEqual(result["phase"]["scene"], "menu")
        self.assertEqual((result["phase"]["begin_qpc"], result["phase"]["stop_qpc"]), (BEGIN, STOP))
        self.assertEqual(result["phase"]["duration_seconds"], 30)
        self.assertEqual(result["gpu_completion_observation"]["count"], 121)

    def test_equal_ticks_and_overlapping_in_flight_intervals_are_valid(self):
        # Consecutive queue observations may share a QPC value; a later
        # submission may precede the previous frame's observed completion.
        rows = timing_rows([(20000, 20020), (20000, 20020), (20001, 20030)] +
                           [(t, t + 10) for t in range(BEGIN, STOP, 250)])
        self.write_rows(rows)
        self.assertTrue(self.analyze()["valid"])

    def test_zero_phase_events_are_reported_as_invalid_not_crashed(self):
        self.write_rows(timing_rows([(1000, 1010), (2000, 2010)]))
        result = self.analyze()
        self.assertFalse(result["valid"])
        self.assertTrue(result["issues"])
        self.assertEqual(result["submission"]["count"], 0)
        self.assertEqual(result["gpu_completion_observation"]["count"], 0)
        self.assertEqual(result["submission"]["frames_per_second"], 0)
        self.assertFalse(result["pacing_valid"])
        self.assertTrue(result["pacing_issues"])
        self.assertTrue(result["frame_integrity"]["valid"])
        for summary in (result["submission"], result["gpu_completion_observation"]):
            for quantile in ("p50", "p95", "p99"):
                self.assertIsNone(summary[f"interframe_gap_{quantile}_ms"])
            self.assertEqual(summary["interframe_gaps_over_100ms"], 0)
            self.assertEqual(summary["interframe_gaps_over_250ms"], 0)

    def test_exact_500ms_gaps_pass_but_larger_gaps_fail(self):
        pairs = [(t, t) for t in range(BEGIN + 500, STOP, 500)]
        self.write_rows(timing_rows(pairs))
        result = self.analyze()
        self.assertTrue(result["valid"], result.get("issues"))
        self.assertEqual(result["submission"]["leading_gap_ms"], 500)
        self.assertEqual(result["submission"]["trailing_gap_ms"], 500)
        self.assertEqual(result["submission"]["max_interframe_gap_ms"], 500)
        self.assertEqual(result["submission"]["interframe_gaps_over_500ms"], 0)
        for case, mutated in (("leading", pairs[1:]), ("trailing", pairs[:-1]),
                              ("internal", pairs[:20] + pairs[21:])):
            with self.subTest(case=case):
                self.write_rows(timing_rows(mutated))
                result = self.analyze()
                self.assertFalse(result["valid"])
                self.assertTrue(result["issues"])
                if case == "internal":
                    self.assertEqual(result["submission"]["interframe_gaps_over_500ms"], 1)
                    self.assertEqual(result["submission"]["max_interframe_gap_ms"], 1000)

    def test_each_stream_has_independent_gap_gates(self):
        # Submissions remain continuous while the first completion is delayed.
        pairs = [(t, max(t, BEGIN + 600)) for t in range(BEGIN, STOP, 250)]
        self.write_rows(timing_rows(pairs))
        report = self.analyze()
        self.assertFalse(report["valid"])
        self.assertEqual(report["submission"]["leading_gap_ms"], 0)
        self.assertEqual(report["gpu_completion_observation"]["leading_gap_ms"], 600)

    def test_header_row_shape_and_event_kind(self):
        for change in ("header", "unknown_type", "missing_column", "extra_column"):
            with self.subTest(change=change):
                self.write_rows(self.rows)
                data = self.timing.read_text(encoding="utf-8")
                lines = data.splitlines(keepends=True)
                if change == "header":
                    lines[0] = lines[0].replace("completion_qpc", "present_end_qpc")
                elif change == "unknown_type":
                    lines[1] = lines[1].replace("offscreen_complete", "present")
                elif change == "missing_column":
                    lines[1] = lines[1].rstrip("\n").rsplit(",", 1)[0] + "\n"
                else:
                    lines[1] = lines[1].rstrip("\n") + ",extra\n"
                self.timing.write_text("".join(lines), encoding="utf-8", newline="")
                with self.assertRaises(ValueError):
                    self.analyze()

    def test_timing_publication_identity_and_final_sentinel(self):
        wrong = self.root / "offscreen-frame-timing-42-9-1-51-0.csv"
        wrong.write_bytes(self.timing.read_bytes())
        with self.assertRaises(ValueError):
            analyzer.analyze(wrong, self.battle)
        self.rows[-1], self.rows[-2] = self.rows[-2], self.rows[-1]
        self.assert_bad_rows(self.rows)

    def test_footer_is_complete_unique_and_reconciled(self):
        for case in ("missing", "duplicate", "wrong_calls", "wrong_retained", "wrong_export",
                     "nonzero_dropped", "nonzero_failed", "nonzero_positive", "invalid_clocks",
                     "io_failure", "wrong_capacity", "unknown_summary"):
            with self.subTest(case=case):
                rows = [dict(row) for row in self.rows]
                summary = {row["status"]: row for row in rows if row["row_type"] == "summary"}
                if case == "missing": rows.remove(summary["export_end"])
                elif case == "duplicate": rows.append(dict(summary["export_end"]))
                elif case == "wrong_calls": summary["calls"]["count"] += 1
                elif case == "wrong_retained": summary["retained"]["count"] -= 1
                elif case == "wrong_export": summary["export_end"]["count"] -= 1
                elif case == "nonzero_dropped": summary["dropped"]["count"] = 1
                elif case == "nonzero_failed": summary["failed"]["count"] = 1
                elif case == "nonzero_positive": summary["positive"]["count"] = 1
                elif case == "invalid_clocks": summary["invalid_clocks"]["count"] = 1
                elif case == "io_failure": summary["io_failures"]["count"] = 1
                elif case == "wrong_capacity": summary["capacity"]["count"] = 32767
                else: summary["export_end"]["status"] = "unknown"
                self.assert_bad_rows(rows)

    def test_owner_epoch_ordinal_and_dimensions_are_checked(self):
        for field, bad in (("owner_session", 2), ("process_id", 43), ("owner_thread_id", 10),
                           ("owner_start_qpc", 51), ("device_epoch", 2),
                           ("backend_frame_ordinal", 999), ("completion_ordinal", 999),
                           ("width", 1280), ("height", 720)):
            with self.subTest(field=field):
                rows = [dict(row) for row in self.rows]
                rows[4][field] = bad
                self.assert_bad_rows(rows)
        rows = [dict(row) for row in self.rows]
        rows[-1]["owner_thread_id"] = 10
        self.assert_bad_rows(rows)

    def test_clock_and_status_validation(self):
        for field, bad in (("submit_qpc", 0), ("completion_qpc", 0),
                           ("cpu_qpc_frequency", 999), ("completion_hresult", -1),
                           ("status", "failed"), ("completion_hresult", 1),
                           ("submit_qpc", "1.5"), ("completion_qpc", "NaN")):
            with self.subTest(field=field, bad=bad):
                rows = [dict(row) for row in self.rows]
                rows[4][field] = bad
                self.assert_bad_rows(rows)
        for field in ("submit_qpc", "completion_qpc"):
            with self.subTest(nonmonotone=field):
                rows = [dict(row) for row in self.rows]
                rows[4][field] = rows[3][field] - 1
                self.assert_bad_rows(rows)
        rows = [dict(row) for row in self.rows]
        rows[4]["completion_qpc"] = rows[4]["submit_qpc"] - 1
        self.assert_bad_rows(rows)

    def test_summary_fields_and_integer_values_are_strict(self):
        for field, bad in (("count", "1.0"), ("count", "-1"), ("count", "NaN"),
                           ("width", "1920")):
            with self.subTest(field=field, bad=bad):
                rows = [dict(row) for row in self.rows]
                rows[-1][field] = bad
                self.assert_bad_rows(rows)

    def test_battle_phase_failures_and_footer_integrity(self):
        for case in ("missing_begin", "duplicate_begin", "out_of_order", "bad_clock",
                     "different_frequency", "wrong_begin_frame", "wrong_stop_frame", "incomplete",
                     "no_attacks", "stop_reason", "engine_exit", "terminal_sample", "records", "bytes"):
            with self.subTest(case=case):
                lines = battle_phases()
                if case == "missing_begin": del lines[3]
                elif case == "duplicate_begin": lines.insert(4, lines[3])
                elif case == "out_of_order": lines[3], lines[8] = lines[8], lines[3]
                elif case == "bad_clock": lines[8] = lines[8].replace("qpc=51000", "qpc=21000")
                elif case == "different_frequency": lines[3] = lines[3].replace("qpc_frequency=1000", "qpc_frequency=999")
                elif case == "wrong_begin_frame": lines[3] = lines[3].replace("frame=151", "frame=152")
                elif case == "wrong_stop_frame": lines[8] = lines[8].replace("frame=601", "frame=600")
                elif case == "incomplete": lines[8] = lines[8].replace("complete=1", "complete=0")
                elif case == "no_attacks": lines[8] = lines[8].replace("measured_attack_samples=4", "measured_attack_samples=0")
                elif case == "stop_reason": lines[9] = lines[9].replace("reason=frame_cap", "reason=wall_cap")
                elif case == "engine_exit": lines[10] = lines[10].replace("engine_exit_code=0", "engine_exit_code=1")
                elif case == "terminal_sample": lines[10] = lines[10].replace("terminal_sample=fresh_cap_sample", "terminal_sample=unavailable_teardown_last_sparse")
                write_battle(self.battle, battle_lines(phases=lines), record_delta=int(case == "records"), byte_delta=int(case == "bytes"))
                with self.assertRaises(ValueError):
                    self.analyze()

    def test_battle_required_warmup_and_stop_contract(self):
        mutations = ((0, "warmup_frames=150", "warmup_frames=149"),
                     (0, "measure_frames=450", "measure_frames=449"),
                     (0, "logic_target_hz=30", "logic_target_hz=60"),
                     (0, "render_pacing=uncapped", "render_pacing=capped"),
                     (0, "resolution=1920x1080", "resolution=1280x720"),
                     (0, "windowed=1", "windowed=0"),
                     (0, "fps_source=present_trace", "fps_source=offscreen"),
                     (8, "fps_source=present_trace", "fps_source=other"),
                     (8, "warmup_frames=150", "warmup_frames=149"),
                     (8, "requested_measure_frames=450", "requested_measure_frames=449"),
                     (8, "actual_measure_frames=450", "actual_measure_frames=449"))
        for index, old, new in mutations:
            with self.subTest(field=old):
                lines = battle_phases()
                self.assertIn(old, lines[index])
                lines[index] = lines[index].replace(old, new)
                write_battle(self.battle, battle_lines(phases=lines))
                with self.assertRaises(ValueError):
                    self.analyze()

    def test_menu_order_clock_state_and_identity(self):
        for case in ("missing", "duplicate", "order", "target20", "target30", "late", "early",
                     "frequency", "frame", "paused", "renderer", "size", "pid", "map_change"):
            with self.subTest(case=case):
                rows = menu_rows()
                if case == "missing": rows.pop()
                elif case == "duplicate": rows.insert(2, dict(rows[1]))
                elif case == "order": rows[1], rows[2] = rows[2], rows[1]
                elif case == "target20": rows[1]["marker_qpc"] += 1
                elif case == "target30": rows[3]["marker_qpc"] += 1
                elif case == "late": rows[2]["observed_qpc"] += 501
                elif case == "early": rows[2]["observed_qpc"] -= 1
                elif case == "frequency": rows[2]["qpc_frequency"] -= 1
                elif case == "frame": rows[3]["logic_frame"] = rows[2]["logic_frame"]
                elif case == "paused": rows[2]["paused"] = 1
                elif case == "renderer": rows[2]["renderer"] = "dx8"
                elif case == "size": rows[2]["width"] = 1280
                elif case == "pid": rows[2]["process_id"] = 43
                else: rows[3]["shell_map_crc"] += 1
                write_csv(self.menu, MENU_HEADER, rows)
                with self.assertRaises(ValueError):
                    self.analyze(self.menu)

    def test_menu_logic_limits(self):
        # Warmup, measurement and the entire capture each get the same boundary allowance.
        for warmup, measured, valid in (
                (603, 900, True), (604, 899, False),
                (600, 903, True), (599, 904, False),
                (602, 901, True), (602, 902, False),
                (800, 900, False), (600, 1200, False),
                (447, 686, True)):
            with self.subTest(warmup=warmup, measured=measured):
                rows = menu_rows()
                rows[1]["logic_frame"] = rows[2]["logic_frame"] = 1 + warmup
                rows[3]["logic_frame"] = 1 + warmup + measured
                write_csv(self.menu, MENU_HEADER, rows)
                if valid:
                    self.assertTrue(self.analyze(self.menu)["valid"])
                else:
                    with self.assertRaisesRegex(ValueError, "exceeds the 30 Hz limit"):
                        self.analyze(self.menu)

    def test_menu_logic_progress_uses_observed_start_and_scheduled_end(self):
        # A late start shortens the interval. Neither late observation earns extra steps.
        # At 67 ms late, 897.99 steps round up within the 0.01 step precision allowance.
        for delay, warmup, measured, valid in (
                (500, 603, 888, True), (500, 604, 887, False), (500, 602, 889, False),
                (67, 600, 901, True), (68, 600, 901, False)):
            with self.subTest(delay=delay, warmup=warmup, measured=measured):
                rows = menu_rows()
                for row in rows[1:3]:
                    row["observed_qpc"] += delay
                    row["logic_frame"] = 1 + warmup
                rows[3]["observed_qpc"] += FREQUENCY // 2
                rows[3]["logic_frame"] = 1 + warmup + measured
                write_csv(self.menu, MENU_HEADER, rows)
                if valid:
                    self.assertTrue(self.analyze(self.menu)["valid"])
                else:
                    with self.assertRaisesRegex(ValueError, "exceeds the 30 Hz limit"):
                        self.analyze(self.menu)

    def test_phase_basename_pid_must_match_timing_owner(self):
        wrong_battle = self.root / "RenderedBattleDiagnostic-43-run.txt"
        write_battle(wrong_battle)
        with self.assertRaises(ValueError): self.analyze(wrong_battle)
        wrong_menu = self.root / "AnimatedMenuBenchmark-markers-43.csv"
        write_csv(wrong_menu, MENU_HEADER, menu_rows())
        with self.assertRaises(ValueError): self.analyze(wrong_menu)

    def test_three_slot_queue_fifo_admission(self):
        tail = [(t, t + 10) for t in range(BEGIN, STOP, 250)]
        # The fourth submit may share the first observation's QPC, but may
        # not precede it: the native query queue has only three slots.
        prefix = [(19000, 19750), (19250, 19750), (19500, 19750), (19750, 19750)]
        self.write_rows(timing_rows(prefix + tail))
        self.assertTrue(self.analyze()["valid"])
        impossible = [(start, 19751) for start, _ in prefix]
        self.write_rows(timing_rows(impossible + tail))
        with self.assertRaises(ValueError):
            self.analyze()

    def test_staged_terminal_sample_and_final_record_order(self):
        for case in ("missing_staged", "duplicate_staged", "staged_after_begin", "staged_frame",
                     "missing_sample", "duplicate_sample", "sample_frame", "sample_tick",
                     "sample_camera", "stop_tick", "stop_complete_order", "record_after_complete"):
            with self.subTest(case=case):
                lines = battle_phases()
                if case == "missing_staged": del lines[1]
                elif case == "duplicate_staged": lines.insert(2, lines[1])
                elif case == "staged_after_begin": lines[1], lines[3] = lines[3], lines[1]
                elif case == "staged_frame": lines[1] = lines[1].replace("frame=1 ", "frame=2 ")
                elif case == "missing_sample": del lines[7]
                elif case == "duplicate_sample": lines.insert(8, lines[7])
                elif case == "sample_frame": lines[7] = lines[7].replace("frame=601", "frame=600")
                elif case == "sample_tick": lines[7] = lines[7].replace("tick=35001", "tick=35002")
                elif case == "sample_camera": lines[7] = lines[7].replace("camera=combat", "camera=other")
                elif case == "stop_tick": lines[9] = lines[9].replace("tick=35001", "tick=35002")
                elif case == "stop_complete_order": lines[9], lines[10] = lines[10], lines[9]
                else: lines.append("RENDERED_BATTLE_DIAGNOSTIC_SAMPLE frame=700 tick=4 camera=combat\n")
                write_battle(self.battle, battle_lines(phases=lines))
                with self.assertRaises(ValueError):
                    self.analyze()

    def test_staged_combat_camera_is_part_of_the_workload(self):
        camera = "camera=(0.0,0.0,0.0)"
        for old, new in (
            (camera, ""), (camera, "camera=combat"), (camera, "camera=(1,2,nan)"),
            ("yaw=default", "yaw=90"), ("pitch=default", "pitch=45"), ("zoom=1", "zoom=2"),
            ("scripted_camera=stopped", "scripted_camera=running"), ("camera_lock=none", "camera_lock=1"),
            ("local_reveal_radius=700", "local_reveal_radius=850"),
            ("frame_cap=600", "frame_cap=601"), ("wall_cap_ms=45000", "wall_cap_ms=180000"),
        ):
            with self.subTest(change=new):
                lines = battle_lines()
                self.assertIn(old, "".join(lines))
                write_battle(self.battle, [line.replace(old, new) for line in lines])
                with self.assertRaises(ValueError):
                    self.analyze()
        lines = [line.replace(camera, "camera=(2883.5,460.0,20.0)") for line in battle_lines()]
        write_battle(self.battle, lines)
        self.assertEqual(self.analyze()["phase"]["workload"]["camera"], "(2883.5,460.0,20.0)")

    def test_each_sparse_sample_is_required_once_and_in_order(self):
        for frame in (1, 151, 301, 451, 601):
            for mutation in ("missing", "duplicate", "out_of_order", "wrong_camera"):
                with self.subTest(frame=frame, mutation=mutation):
                    lines = battle_lines("mechanized_512")
                    prefix = f"RENDERED_BATTLE_DIAGNOSTIC_SAMPLE frame={frame} "
                    index = next(i for i, line in enumerate(lines) if line.startswith(prefix))
                    if mutation == "missing":
                        del lines[index]
                    elif mutation == "duplicate":
                        lines.insert(index, lines[index])
                    elif mutation == "out_of_order":
                        lines[index - 1], lines[index] = lines[index], lines[index - 1]
                    else:
                        lines[index] = lines[index].replace("camera=combat", "camera=other")
                    write_battle(self.battle, lines)
                    with self.assertRaises(ValueError):
                        self.analyze()

    def test_sparse_sample_state_clocks_and_counters_must_reconcile(self):
        for index, old, new in (
            (1, "tick=1 ", "tick=2 "), (3, "tick=5001", "tick=5002"),
            (3, "alive1=256", "alive1=255"), (4, "attacking=10", "attacking=9"),
            (5, "frame=301", "frame=302"), (5, "tick=15001", "tick=15002"),
            (5, "elapsed_ms=15000", "elapsed_ms=15001"), (5, "health0=10.000", "health0=nan"),
            (5, "position_sum1=20.000", "position_sum1=inf"), (5, "alive0=250", "alive0=-1"),
            (5, "alive0=250", "alive0=257"), (6, "attacking=10", "attacking=501"),
            (8, "measured_attack_samples=4", "measured_attack_samples=3"),
            (8, "measured_loss_samples=3", "measured_loss_samples=4"),
            (10, "attack_samples=4", "attack_samples=5"), (10, "loss_samples=3", "loss_samples=4"),
        ):
            with self.subTest(index=index, old=old):
                lines = battle_phases()
                self.assertIn(old, lines[index])
                lines[index] = lines[index].replace(old, new)
                write_battle(self.battle, battle_lines(phases=lines))
                with self.assertRaises(ValueError):
                    self.analyze()

    def test_battle_sample_ticks_can_wrap_after_staging(self):
        lines = battle_phases()
        for index in (0, 1, 2):
            lines[index] = lines[index].replace("tick=1 ", "tick=4294967295 ")
        lines[2] = lines[2].replace("tick=4294967295 elapsed_ms=0", "tick=0 elapsed_ms=1")
        for index in range(3, 10):
            for tick in (5001, 15001, 25001, 35001):
                lines[index] = lines[index].replace(f"tick={tick} ", f"tick={tick - 2} ")
        write_battle(self.battle, battle_lines(phases=lines))
        self.assertTrue(self.analyze()["valid"])

    def test_battle_rejects_phase_qpc_only_changes_across_tick_origins_and_wrap(self):
        # These retain the original sample/tick records and footer values. The
        # shorter measured windows are fully covered by valid timing events.
        changes = ((0, 16000, 13000), (0, 16000, 19000),
                   (3, 21000, 18000), (3, 21000, 24000),
                   (8, 51000, 48000), (8, 51000, 54000))
        for origin in (1, 3000000000, 0xffffffff - 19999):
            original = battle_phases_with_tick_origin(origin)
            write_battle(self.battle, battle_lines(phases=original))
            self.assertTrue(self.analyze()["valid"])
            footer = self.battle.read_bytes().splitlines()[-1]
            for index, old, new in changes:
                with self.subTest(origin=origin, index=index, new=new):
                    lines = list(original)
                    before, after = f"qpc={old} ", f"qpc={new} "
                    self.assertIn(before, lines[index])
                    lines[index] = lines[index].replace(before, after)
                    write_battle(self.battle, battle_lines(phases=lines))
                    self.assertEqual(self.battle.read_bytes().splitlines()[-1], footer)
                    with self.assertRaisesRegex(ValueError, "battle phase QPC/tick elapsed mismatch"):
                        self.analyze()

    def test_battle_phase_clock_delays_are_bounded_in_either_direction(self):
        for index, qpc in ((0, 16000), (3, 21000), (8, 51000)):
            for delta in (-101, -100, -16, 16, 100, 101):
                with self.subTest(index=index, delta=delta):
                    lines = battle_phases()
                    lines[index] = lines[index].replace(f"qpc={qpc} ", f"qpc={qpc + delta} ")
                    write_battle(self.battle, battle_lines(phases=lines))
                    if abs(delta) <= 100:
                        # The tick is sampled before QPC, but relative boundary
                        # delays may differ in either direction.
                        self.assertTrue(self.analyze()["valid"])
                    else:
                        with self.assertRaisesRegex(ValueError, "battle phase QPC/tick elapsed mismatch"):
                            self.analyze()

    def test_battle_rejects_common_phase_shift_against_final_submission(self):
        # Recorded submissions still cover the entire shifted interval.
        pairs = [(t, t + 10) for t in range(BEGIN - 3000, STOP + 1, 250)]
        self.write_rows(timing_rows(pairs))
        for shift in (0, 500, 501, 3000):
            with self.subTest(shift=shift):
                lines = battle_phases()
                for index, qpc in ((0, 16000), (3, 21000), (8, 51000)):
                    lines[index] = lines[index].replace(f"qpc={qpc} ", f"qpc={qpc - shift} ")
                write_battle(self.battle, battle_lines(phases=lines))
                result = self.analyze()
                self.assertTrue(result["frame_integrity"]["valid"])
                self.assertEqual(result["submission"]["count"], 120)
                self.assertEqual(result["valid"], shift <= 500)
                if shift > 500:
                    self.assertIn("past the stop marker", result["pacing_issues"][0])

    def test_menu_continues_submitting_after_stop(self):
        self.write_rows(timing_rows([(t, t + 10) for t in range(BEGIN, STOP + 1001, 250)]))
        self.assertTrue(self.analyze(self.menu)["valid"])

    def test_battle_phase_clock_checks_full_span_independently(self):
        # Each adjacent interval differs by 60 ms, but the full span differs
        # by 120 ms; checking only adjacent pairs would accept it.
        lines = battle_phases()
        lines[0] = lines[0].replace("qpc=16000 ", "qpc=15940 ")
        lines[8] = lines[8].replace("qpc=51000 ", "qpc=51060 ")
        write_battle(self.battle, battle_lines(phases=lines))
        with self.assertRaisesRegex(ValueError, "warmup_begin to measurement_stop"):
            self.analyze()

    def test_battle_phase_clock_tolerance_uses_frequency_without_rounding(self):
        lines = battle_phases()
        for index, old, new in ((0, 16000, 320), (3, 21000, 420), (8, 51000, 1020)):
            lines[index] = (lines[index].replace(f"qpc={old} ", f"qpc={new} ")
                                         .replace("qpc_frequency=1000 ", "qpc_frequency=20 "))
        lines[3] = lines[3].replace("qpc=420 ", "qpc=422 ")  # exactly 100 ms
        write_battle(self.battle, battle_lines(phases=lines))
        analyzer.read_phase(self.battle)
        lines[3] = lines[3].replace("qpc=422 ", "qpc=423 ")  # 150 ms
        write_battle(self.battle, battle_lines(phases=lines))
        with self.assertRaisesRegex(ValueError, "battle phase QPC/tick elapsed mismatch"):
            analyzer.read_phase(self.battle)

    def test_battle_logic_duration_bounds_with_coherent_clocks_and_events(self):
        warmup = "warmup_begin to measurement_begin"
        measurement = "measurement_begin to measurement_stop"
        full = "warmup_begin to measurement_stop"
        for warmup_ms, measured_ms, failure in (
                (1000, 3000, warmup), (1000, 30000, warmup), (20000, 3000, measurement),
                (4900, 15100, None), (4899, 15100, warmup),
                (5100, 14900, None), (5100, 14899, measurement),
                (4950, 14950, None), (4950, 14949, full),
                (5000, 15000, None)):
            for profile in (None, "combined_arms_512"):
                with self.subTest(warmup=warmup_ms, measured=measured_ms, profile=profile):
                    lines = battle_phases(profile, warmup_ms=warmup_ms, measured_ms=measured_ms)
                    write_battle(self.battle, battle_lines(profile, lines))
                    begin = 16000 + warmup_ms
                    stop = begin + measured_ms
                    self.write_rows(timing_rows([(t, t + 1) for t in range(16000, stop, 10)]))
                    if failure:
                        with self.assertRaisesRegex(ValueError, "battle phase faster than 30 Hz: " + failure):
                            self.analyze()
                    else:
                        result = self.analyze()
                        self.assertTrue(result["valid"], result["issues"])
                        self.assertEqual(result["phase"]["duration_seconds"], measured_ms / 1000)

    def test_battle_logic_minimum_checks_each_clock_without_rounding(self):
        # Keep the clocks within 1 ms while moving each across the warmup limit.
        for tick_ms, qpc_ticks, valid in ((4900, 49000, True), (4900, 48999, False),
                                          (4899, 49000, False)):
            with self.subTest(tick_ms=tick_ms, qpc_ticks=qpc_ticks):
                lines = battle_phases(warmup_ms=tick_ms)
                for index, old, qpc in ((0, 16000, 160000), (3, 16000 + tick_ms, 160000 + qpc_ticks),
                                        (8, 46000 + tick_ms, 460000 + qpc_ticks)):
                    lines[index] = lines[index].replace(f"qpc={old} qpc_frequency=1000 ",
                                                        f"qpc={qpc} qpc_frequency=10000 ")
                write_battle(self.battle, battle_lines(phases=lines))
                if valid:
                    analyzer.read_phase(self.battle)
                else:
                    with self.assertRaisesRegex(ValueError, "battle phase faster than 30 Hz"):
                        analyzer.read_phase(self.battle)

    def test_battle_elapsed_clock_check_does_not_assume_nominal_logic_fps(self):
        lines = battle_phases("combined_arms_512")
        replacements = (
            ("tick=35001 ", "tick=70001 "), ("tick=25001 ", "tick=50001 "),
            ("tick=15001 ", "tick=30001 "), ("tick=5001 ", "tick=10001 "),
            ("elapsed_ms=35000 ", "elapsed_ms=70000 "), ("elapsed_ms=25000 ", "elapsed_ms=50000 "),
            ("elapsed_ms=15000 ", "elapsed_ms=30000 "), ("elapsed_ms=5000 ", "elapsed_ms=10000 "),
            ("qpc=21000 ", "qpc=26000 "), ("qpc=51000 ", "qpc=86000 "),
        )
        for old, new in replacements:
            lines = [line.replace(old, new) for line in lines]
        write_battle(self.battle, battle_lines("combined_arms_512", phases=lines))
        pairs = [(tick, tick + 10) for tick in range(26000, 86000, 250)] + [(86000, 86010)]
        self.write_rows(timing_rows(pairs))
        result = self.analyze()
        self.assertTrue(result["valid"], result.get("issues"))
        self.assertEqual(result["phase"]["duration_seconds"], 60)
        self.assertEqual(result["submission"]["frames_per_second"], 4)

    def test_battle_frames_are_relative_to_the_staged_frame(self):
        lines = battle_phases()
        for index, line in enumerate(lines):
            lines[index] = (line.replace("frame=601 ", "frame=701 ")
                                .replace("frame=451 ", "frame=551 ")
                                .replace("frame=301 ", "frame=401 ")
                                .replace("frame=151 ", "frame=251 ")
                                .replace("frame=1 ", "frame=101 "))
        write_battle(self.battle, battle_lines(phases=lines))
        self.assertTrue(self.analyze()["valid"])

    def test_all_six_named_profiles_match_the_native_phase_contract(self):
        for profile in ("combined_arms_256", "combined_arms_512", "mechanized_256", "mechanized_512",
                        "infantry_line_256", "infantry_line_512"):
            with self.subTest(profile=profile):
                write_battle(self.battle, battle_lines(profile))
                result = self.analyze()
                self.assertTrue(result["valid"], result.get("issues"))
                self.assertEqual(result["phase"]["profile_id"], profile)

    def test_battle_phase_fields_follow_native_grammar(self):
        for profile in (None, "combined_arms_512"):
            base = battle_lines(profile)
            for phase, extra in (("warmup_begin", "complete=1"),
                                 ("measurement_begin", "rigid_metrics_status=0"),
                                 ("measurement_stop", "logic_target_hz=999999")):
                prefix = "RENDERED_BATTLE_BENCHMARK_PHASE phase=" + phase + " "
                index = next(i for i, line in enumerate(base) if line.startswith(prefix))
                line = base[index]
                for change in (line.rstrip() + " " + extra + "\n",
                               line.rstrip() + " unknown=1\n",
                               line.rstrip() + " tick=1\n",
                               line.replace(prefix, prefix + "garbage "),
                               line.replace(" phase=", "  phase="),
                               line.replace("qpc_frequency=1000", 'qpc_frequency="1000"')):
                    with self.subTest(profile=profile, phase=phase, change=change):
                        lines = base.copy()
                        lines[index] = change
                        write_battle(self.battle, lines)
                        with self.assertRaises(ValueError):
                            self.analyze()

    def test_battle_rigid_metrics_require_consistent_named_snapshots(self):
        profile = "combined_arms_512"
        base = battle_lines(profile)
        write_battle(self.battle, base)
        self.assertTrue(self.analyze()["valid"])

        def snapshot(frame, draws):
            return (f" rigid_metrics_schema={analyzer.r1.RIGID_METRICS_SCHEMA} rigid_metrics_status=0"
                    f" rigid_logic_frame={frame} rigid_captured_draws={draws} rigid_instanced_batches=0"
                    " rigid_instanced_instances=0 rigid_singleton_ordinary=0 rigid_unsupported_fallbacks=0"
                    " rigid_ordinary_fallback_draws=0 rigid_rejected_draws=0")

        warm, stop = snapshot(1, 10), snapshot(601, 20)

        def with_metrics(lines):
            return [line.rstrip() + (warm if " phase=warmup_begin " in line else
                                     stop if " phase=measurement_stop " in line else "") + "\n"
                    for line in lines]

        complete = with_metrics(base)
        write_battle(self.battle, complete)
        self.assertTrue(self.analyze()["valid"])
        # Preserve the native publication footer byte for byte.
        original = self.battle.read_bytes()
        changed = original.replace(b"rigid_metrics_status=0 rigid_logic_frame=601",
                                   b"logic_target_hz=999999 rigid_logic_frame=601")
        self.assertNotEqual(changed, original)
        self.assertEqual(len(changed), len(original))
        self.battle.write_bytes(changed)
        with self.assertRaises(ValueError):
            self.analyze()

        for old, new in ((warm, ""), (stop, ""), (" rigid_rejected_draws=0", ""),
                         ("rigid_metrics_status=0", "rigid_metrics_status=9"),
                         ("rigid_logic_frame=601", "rigid_logic_frame=600"),
                         ("rigid_captured_draws=20", "rigid_captured_draws=9"),
                         ("rigid_captured_draws=20", f"rigid_captured_draws={2**64}")):
            with self.subTest(old=old, new=new):
                lines = [line.replace(old, new) for line in complete]
                self.assertNotEqual(lines, complete)
                write_battle(self.battle, lines)
                with self.assertRaises(ValueError):
                    self.analyze()
        write_battle(self.battle, with_metrics(battle_lines()))
        with self.assertRaises(ValueError):
            self.analyze()

    def test_named_fortress_placement_matches_density_and_geometry(self):
        for profile in ("combined_arms_256", "combined_arms_512", "mechanized_256",
                        "infantry_line_256", "infantry_line_512"):
            total = int(profile.rsplit("_", 1)[1])
            pairs = total * (total - 1) // 2
            for old, new in (
                (f"nominal_units={total}", f"nominal_units={512 if total == 256 else 256}"),
                (f"nominal_pairs={pairs}", f"nominal_pairs={pairs - 1}"),
                ("grid_step=52", "grid_step=42"), ("band_step=208", "band_step=148"),
                ("formation_x=459", "formation_x=746"), ("formation_y=416", "formation_y=278"),
                (f"domain_trials_per_arena={9 * total}", "domain_trials_per_arena=1"),
                (f"max_valid_units={total}", "max_valid_units=1"),
            ):
                with self.subTest(profile=profile, field=old):
                    lines = battle_lines(profile)
                    index = next(i for i, line in enumerate(lines) if old in line)
                    lines[index] = lines[index].replace(old, new)
                    write_battle(self.battle, lines)
                    with self.assertRaisesRegex(ValueError, old.partition("=")[0]):
                        self.analyze()

    def test_battle_setup_records_must_be_unique_complete_and_before_warmup(self):
        for name in ("DIAGNOSTIC_BEGIN", "DIAGNOSTIC_START", "DIAGNOSTIC_PREFLIGHT_SUMMARY",
                     "DIAGNOSTIC_ROSTER", "BENCHMARK_LAYOUT", "BENCHMARK_GEOMETRY_PASS",
                     "BENCHMARK_PLANNER_SUMMARY"):
            for change in ("missing", "duplicate", "late"):
                with self.subTest(marker=name, change=change):
                    lines = battle_lines("mechanized_512")
                    index = next(i for i, line in enumerate(lines) if line.startswith("RENDERED_BATTLE_" + name + " "))
                    if change == "missing":
                        del lines[index]
                    elif change == "duplicate":
                        lines.insert(index, lines[index])
                    else:
                        lines.insert(-1, lines.pop(index))
                    write_battle(self.battle, lines)
                    with self.assertRaises(ValueError):
                        self.analyze()

    def test_seed_map_and_loaded_identity_must_match(self):
        for marker, old, new in (
            *((name, "seed=637808953", "seed=42") for name in ("BEGIN", "START", "STAGED", "COMPLETE")),
            ("BEGIN", "map=Fortress_Avalanche", "map=Other"),
            ("START", "Fortress Avalanche.map", "Other.map"),
            ("START", r'map="Maps\Fortress Avalanche\Fortress Avalanche.map"', "map=Fortress_Avalanche"),
            ("START", "expected_teams=4v4", "expected_teams=8"),
            ("START", "expected_ai=7", "seed=637808953 expected_ai=7"),
            ("START", 'map="Maps', 'map="Other" trailing="Maps'),
            ("PREFLIGHT_SUMMARY", "loaded_identity_valid=1", "loaded_identity_valid=0"),
            ("PREFLIGHT_SUMMARY", "map_crc=12345678", "map_crc=DEADBEEF"),
            ("STAGED", "map_size=1000", "map_size=1001"),
        ):
            with self.subTest(marker=marker, change=new):
                lines = battle_lines()
                index = next(i for i, line in enumerate(lines) if line.startswith("RENDERED_BATTLE_DIAGNOSTIC_" + marker + " "))
                self.assertIn(old, lines[index])
                lines[index] = lines[index].replace(old, new)
                write_battle(self.battle, lines)
                with self.assertRaises(ValueError):
                    self.analyze()
        for profile, old, new in (
            (None, "637808953", "42"), (None, "12345678", "xyz"),
            ("mechanized_512", "map_crc=B5AAEB44", ""),
            ("mechanized_512", "B5AAEB44", "12345678"),
            ("mechanized_512", "3021429", "3021428"),
            ("mechanized_512", "R2_Mechanized_Arena", "Fortress_Avalanche"),
            ("mechanized_512", "layout_schema=2", "layout_schema=1"),
        ):
            with self.subTest(profile=profile, old=old):
                lines = battle_lines(profile)
                self.assertIn(old, "".join(lines))
                write_battle(self.battle, [line.replace(old, new) for line in lines])
                with self.assertRaises(ValueError):
                    self.analyze()

    def test_roster_slots_templates_contract_and_unique_object_ids(self):
        for profile in (None, "combined_arms_512"):
            for old, new in (
                ("slot=0", "slot=1"), ("slot=0", "slot=0 slot=0"), ("team=0", "team=1"),
                ("count=64", "count=63"), ("FactionAmerica", "FactionChina"),
                ("AmericaTankCrusader:8", "AmericaTankCrusader:9"),
                ("ids=1,", "ids="), ("ids=1,", "ids=2,"), ("ids=1,", "ids=65,"),
                ("ids=1,", "ids=0,"), ("ids=1,", "ids=1,,"), ("ids=1,", "ids=4294967296,"),
                (" ids=", " profile_id=mechanized_512 ids="),
                *((("unit_type_sequence=0123", "unit_type_sequence=1023"),
                   ("roster.combined-arms", "roster.mechanized"),
                   ("profile_id=combined_arms", "profile_id=mechanized")) if profile else ()),
            ):
                with self.subTest(profile=profile, change=new):
                    lines = battle_lines(profile)
                    index = next(i for i, line in enumerate(lines) if "ROSTER slot=0 " in line)
                    self.assertIn(old, lines[index])
                    lines[index] = lines[index].replace(old, new)
                    write_battle(self.battle, lines)
                    with self.assertRaises(ValueError):
                        self.analyze()

    def test_profile_roster_and_terminal_state_must_agree(self):
        for index, old, new in (
            (0, "roster.mechanized-256", "roster.combined-arms-256"),
            (0, "units_per_player=32", "units_per_player=64"), (0, "total_units=256", "total_units=512"),
            (2, "created=256", "created=512"), (11, "created=256", "created=512"),
            (8, "attacking=10", "attacking=0"), (10, "alive1=125", "alive1=124"),
        ):
            with self.subTest(index=index, field=old):
                lines = battle_phases("mechanized_256")
                self.assertIn(old, lines[index])
                lines[index] = lines[index].replace(old, new)
                write_battle(self.battle, battle_lines("mechanized_256", phases=lines))
                with self.assertRaises(ValueError):
                    self.analyze()

    def test_invalid_menu_settings_rejected_even_if_stable(self):
        for key in ("requested_cap_fps", "terrain_lod", "preference_cap_enabled", "limiter_enabled", "dynamic_lod"):
            with self.subTest(key=key):
                rows = menu_rows()
                for row in rows:
                    row[key] = "NaN"
                write_csv(self.menu, MENU_HEADER, rows)
                with self.assertRaises(ValueError):
                    self.analyze(self.menu)

    def test_named_profile_marker_and_phase_identity_are_bound(self):
        for case in ("missing_profile", "duplicate_profile", "profile_after_warmup", "schema", "profile_id",
                     "unknown_profile", "marker_contract", "phase_contract", "missing_phase_identity",
                     "mixed_phase_identity", "orphan_identity"):
            with self.subTest(case=case):
                lines = battle_phases("combined_arms_256")
                if case == "missing_profile": del lines[0]
                elif case == "duplicate_profile": lines.insert(1, lines[0])
                elif case == "profile_after_warmup": lines[0], lines[1] = lines[1], lines[0]
                elif case == "schema": lines[0] = lines[0].replace("profile.v1", "profile.v2")
                elif case == "profile_id": lines[0] = lines[0].replace("id=combined_arms_256", "id=mechanized_256")
                elif case == "unknown_profile": lines = [line.replace("combined_arms_256", "other_256") for line in lines]
                elif case == "marker_contract": lines[0] = lines[0].replace("normal30hz", "wrong30hz")
                elif case == "phase_contract": lines[1] = lines[1].replace("normal30hz", "wrong30hz")
                elif case == "missing_phase_identity": lines[4] = lines[4].replace(" profile_id=combined_arms_256", "")
                elif case == "mixed_phase_identity": lines[4] = lines[4].replace("profile_id=combined_arms_256", "profile_id=mechanized_256")
                else:
                    lines = battle_phases()
                    lines[0] = lines[0].rstrip("\n") + " profile_id=combined_arms_256\n"
                write_battle(self.battle, battle_lines("combined_arms_256", phases=lines))
                with self.assertRaises(ValueError):
                    self.analyze()

    def test_menu_native_shared_observations_and_map_identity(self):
        for case in ("ready_clock", "shared_clock", "bad_hex", "empty_map", "bad_crc", "negative_crc",
                     "map_name_change", "requested_cap_change", "preference_change", "limiter_change",
                     "terrain_change", "dynamic_change"):
            with self.subTest(case=case):
                rows = menu_rows()
                if case == "ready_clock": rows[0]["observed_qpc"] += 1
                elif case == "shared_clock": rows[1]["observed_qpc"] += 1
                elif case == "bad_hex":
                    for row in rows: row["shell_map_hex"] = "XX"
                elif case == "empty_map":
                    for row in rows: row["shell_map_hex"] = ""
                elif case == "bad_crc":
                    for row in rows: row["shell_map_crc"] = 2 ** 32
                elif case == "negative_crc":
                    for row in rows: row["shell_map_crc"] = -1
                elif case == "map_name_change": rows[3]["shell_map_hex"] = "41"
                elif case == "requested_cap_change": rows[3]["requested_cap_fps"] += 1
                elif case == "preference_change": rows[3]["preference_cap_enabled"] = 0
                elif case == "limiter_change": rows[3]["limiter_enabled"] = 1
                elif case == "terrain_change": rows[3]["terrain_lod"] -= 1
                else: rows[3]["dynamic_lod"] = 1
                write_csv(self.menu, MENU_HEADER, rows)
                with self.assertRaises(ValueError):
                    self.analyze(self.menu)

    def test_pending_siblings_reject_unpublished_evidence(self):
        for path in (self.timing, self.battle, self.menu):
            with self.subTest(path=path.name):
                pending = path.with_name(path.name + ".pending")
                pending.write_text("partial", encoding="utf-8")
                with self.assertRaises(ValueError):
                    self.analyze(self.menu if path == self.menu else self.battle)
                pending.unlink()

    def test_unterminated_final_record_rejects_truncation(self):
        for path in (self.timing, self.battle, self.menu):
            with self.subTest(path=path.name):
                content = path.read_bytes()
                self.assertTrue(content.endswith(b"\n"))
                path.write_bytes(content[:-1])
                with self.assertRaises(ValueError):
                    self.analyze(self.menu if path == self.menu else self.battle)
                path.write_bytes(content)

    def test_nearest_rank_gap_percentiles_and_strict_thresholds(self):
        # Twenty gaps make the nearest-rank p50/p95/p99 unambiguous and
        # distinguish them from interpolated percentiles. Exact threshold
        # gaps must not enter the strictly-greater counts.
        gaps = [50] * 10 + [100] * 3 + [101] * 2 + [250] * 2 + [251, 500, 501]
        timestamps = [BEGIN]
        for gap in gaps:
            timestamps.append(timestamps[-1] + gap)
        self.write_rows(timing_rows([(t, t) for t in timestamps]))
        result = self.analyze()
        self.assertFalse(result["valid"])  # terminal coverage is intentionally absent
        self.assertTrue(result["frame_integrity"]["valid"])
        for summary in (result["submission"], result["gpu_completion_observation"]):
            self.assertEqual(summary["count"], 21)
            self.assertEqual(summary["interframe_gap_p50_ms"], 50)
            self.assertEqual(summary["interframe_gap_p95_ms"], 500)
            self.assertEqual(summary["interframe_gap_p99_ms"], 501)
            self.assertEqual(summary["max_interframe_gap_ms"], 501)
            self.assertEqual(summary["interframe_gaps_over_100ms"], 7)
            self.assertEqual(summary["interframe_gaps_over_250ms"], 3)
            self.assertEqual(summary["interframe_gaps_over_500ms"], 1)

    def test_single_measured_frame_has_null_percentiles(self):
        self.write_rows(timing_rows([(BEGIN + 100, BEGIN + 110)]))
        result = self.analyze()
        self.assertFalse(result["valid"])
        self.assertTrue(result["frame_integrity"]["valid"])
        for summary in (result["submission"], result["gpu_completion_observation"]):
            self.assertEqual(summary["count"], 1)
            for quantile in ("p50", "p95", "p99"):
                self.assertIsNone(summary[f"interframe_gap_{quantile}_ms"])
            self.assertEqual(summary["interframe_gaps_over_100ms"], 0)
            self.assertEqual(summary["interframe_gaps_over_250ms"], 0)
            self.assertEqual(summary["interframe_gaps_over_500ms"], 0)

    def test_missing_integrity_preserves_pacing_and_metrics(self):
        self.integrity.unlink()
        result = self.analyze()
        self.assertFalse(result["valid"])
        self.assertTrue(result["pacing_valid"])
        self.assertEqual(result["pacing_issues"], [])
        self.assertFalse(result["frame_integrity"]["valid"])
        self.assertIsNone(result["frame_integrity"]["receipt"])
        self.assertTrue(result["frame_integrity"]["issues"])
        self.assertTrue(result["issues"])
        self.assertEqual(result["submission"]["count"], 120)
        self.assertEqual(result["gpu_completion_observation"]["count"], 121)
        self.assertAlmostEqual(result["submission"]["frames_per_second"], 4.0)

    def test_structurally_malformed_integrity_reports_without_losing_metrics(self):
        good = self.integrity.read_bytes()
        header, row = good.split(b"\r\n", 1)
        cases = {
            "header": good.replace(b"failed_begins", b"fail_begins", 1),
            "missing_row": header + b"\r\n",
            "duplicate_row": good + row,
            "missing_column": header + b"\r\n42,offscreen,123,123,0,123\r\n",
            "extra_column": header + b"\r\n42,offscreen,123,123,0,123,123,1\r\n",
            "fraction": header + b"\r\n42,offscreen,123.0,123,0,123,123\r\n",
            "negative": header + b"\r\n42,offscreen,123,123,-1,123,123\r\n",
            "overflow": header + b"\r\n42,offscreen,18446744073709551616,123,0,123,123\r\n",
            "utf8": good.replace(b"offscreen", b"\xff", 1),
            "unterminated": good[:-1],
            "bad_csv": header + b'\r\n42,"offscreen,123,123,0,123,123\r\n',
        }
        for case, content in cases.items():
            with self.subTest(case=case):
                self.integrity.write_bytes(content)
                result = self.analyze()
                self.assertFalse(result["valid"])
                self.assertTrue(result["pacing_valid"])
                self.assertFalse(result["frame_integrity"]["valid"])
                self.assertIsNone(result["frame_integrity"]["receipt"])
                self.assertTrue(result["issues"])
                self.assertEqual(result["submission"]["count"], 120)
                self.assertEqual(result["gpu_completion_observation"]["count"], 121)

    def test_invalid_integrity_counts_identity_and_mode_remain_visible(self):
        count = 123
        cases = {
            "zero": dict(requested=0, submitted=0, terminal=0, successful=0),
            "failed_begin": dict(failed_begins=1),
            "requested_missing": dict(requested=count - 1),
            "submitted_missing": dict(submitted=count - 1),
            "terminal_missing": dict(terminal=count - 1),
            "successful_missing": dict(successful=count - 1),
            "all_equal_but_short": dict(requested=count - 1, submitted=count - 1,
                                        terminal=count - 1, successful=count - 1),
            "all_equal_but_extra": dict(requested=count + 1, submitted=count + 1,
                                        terminal=count + 1, successful=count + 1),
            "pid": dict(pid=43),
            "mode": dict(mode="windowed"),
        }
        expected = dict(pid=PID, mode="offscreen", requested=count, submitted=count,
                        failed_begins=0, terminal=count, successful=count)
        for case, overrides in cases.items():
            with self.subTest(case=case):
                write_integrity(self.integrity, count, **overrides)
                result = self.analyze()
                self.assertFalse(result["valid"])
                self.assertTrue(result["pacing_valid"])
                self.assertFalse(result["frame_integrity"]["valid"])
                self.assertEqual(result["frame_integrity"]["receipt"], {**expected, **overrides})
                self.assertTrue(result["frame_integrity"]["issues"])
                self.assertTrue(result["issues"])
                self.assertEqual(result["submission"]["count"], 120)
                self.assertEqual(result["gpu_completion_observation"]["count"], 121)

    def test_pacing_and_integrity_failures_are_reported_independently(self):
        self.write_rows(timing_rows([(1000, 1010), (2000, 2010)]))
        self.integrity.unlink()
        result = self.analyze()
        self.assertFalse(result["valid"])
        self.assertFalse(result["pacing_valid"])
        self.assertFalse(result["frame_integrity"]["valid"])
        self.assertTrue(all(issue in result["issues"] for issue in result["pacing_issues"]))
        self.assertTrue(all("frame integrity: " + issue in result["issues"]
                            for issue in result["frame_integrity"]["issues"]))
        self.assertEqual(result["submission"]["count"], 0)

    def test_explicit_integrity_override_api_and_cli(self):
        override = self.root / "receipt-for-this-run.csv"
        self.integrity.replace(override)
        self.assertFalse(self.analyze()["valid"])
        result = analyzer.analyze(self.timing, self.battle, override)
        self.assertTrue(result["valid"], result.get("issues"))
        completed = subprocess.run(
            [sys.executable, "-B", str(HERE / "analyze_offscreen.py"), str(self.timing),
             str(self.battle), "--integrity-csv", str(override)],
            capture_output=True, text=True, check=False)
        self.assertEqual(completed.returncode, 0, completed.stderr)
        cli_result = json.loads(completed.stdout)
        self.assertTrue(cli_result["valid"])
        self.assertTrue(cli_result["frame_integrity"]["valid"])

    def test_cli_exit_codes_and_json(self):
        script = HERE / "analyze_offscreen.py"
        def run(*args):
            return subprocess.run([sys.executable, "-B", str(script), *map(str, args)],
                                  capture_output=True, text=True, check=False)
        ok = run(self.timing, self.battle)
        self.assertEqual(ok.returncode, 0, ok.stderr)
        self.assertTrue(json.loads(ok.stdout)["valid"])
        self.write_rows(timing_rows([(1000, 1010), (2000, 2010)]))
        no_data = run(self.timing, self.battle)
        self.assertEqual(no_data.returncode, 1, no_data.stderr)
        self.assertFalse(json.loads(no_data.stdout)["valid"])
        bad = run(self.timing, self.root / "missing.txt")
        self.assertEqual(bad.returncode, 1, bad.stderr)
        self.assertFalse(json.loads(bad.stdout)["valid"])
        self.assertEqual(json.loads(bad.stdout)["scope"], "timing_and_frame_integrity_only")
        self.assertEqual(run().returncode, 2)
        self.assertEqual(run(self.timing, self.battle, self.menu).returncode, 2)


if __name__ == "__main__":
    unittest.main()
