#!/usr/bin/env python3
"""Summarize native Zero Hour offscreen timing, phase markers, and frame integrity."""

import argparse
import csv
import importlib.util
import io
import json
from pathlib import Path
import re
import sys


SCHEMA = "ggc.offscreen-analysis.v1"
TIMING_HEADER = (
    "row_type,owner_session,process_id,owner_thread_id,owner_start_qpc,device_epoch,"
    "backend_frame_ordinal,completion_ordinal,submit_qpc,completion_qpc,cpu_qpc_frequency,"
    "completion_hresult,width,height,status,count"
).split(",")
FOOTER_KEYS = {
    "capacity", "calls", "retained", "dropped", "s_ok", "positive", "failed",
    "invalid_clocks", "io_failures", "export_end",
}
MENU_HEADER = (
    "row_type,process_id,title,marker_qpc,observed_qpc,qpc_frequency,logic_frame,game_mode,"
    "shell_active,main_menu_visible,shell_map_hex,shell_map_crc,requested_cap_fps,"
    "preference_cap_enabled,limiter_enabled,actual_cap_enabled,effective_cap_fps,"
    "effective_cap_raw,logic_scaling_enabled,logic_limit_fps,actual_logic_fps,"
    "time_multiplier,time_fast,tivo_fast,paused,time_frozen,game_halted,replay,headless,"
    "windowed,renderer,width,height,terrain_lod,dynamic_lod"
).split(",")
CAPACITY = 32768
MAX_PENDING_FRAMES = 3
SCOPE = "timing_and_frame_integrity_only"
WORKLOAD_MARKERS = (
    "DIAGNOSTIC_BEGIN", "DIAGNOSTIC_START", "DIAGNOSTIC_PREFLIGHT_SUMMARY",
    "BENCHMARK_LAYOUT", "BENCHMARK_GEOMETRY_PASS", "BENCHMARK_PLANNER_SUMMARY",
    "DIAGNOSTIC_ROSTER",
)
GAP_LIMIT_MS = 500
# Includes GetTickCount quantization and work between its read and the phase QPC.
# Larger disagreements make the elapsed measurement interval ambiguous.
BATTLE_QPC_TICK_TOLERANCE_MS = 100
# GameEngine can carry a partial logic step and credit one capped update
# spanning a marker. Allow two 30 Hz steps plus a third for clock granularity
# and rounding, once per interval. Stalls can only increase the duration.
BATTLE_LOGIC_TOLERANCE_MS = 100
FRAME_INTEGRITY_HEADER = "pid,mode,requested,submitted,failed_begins,terminal,successful".split(",")


# Resolve the sibling even when this script is loaded by path from another directory.
_spec = importlib.util.spec_from_file_location("analyze_r1", Path(__file__).resolve().with_name("analyze_r1.py"))
r1 = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(r1)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def unsigned(value, label):
    require(re.fullmatch(r"0|[1-9][0-9]{0,19}", value or ""), f"invalid integer for {label}")
    number = int(value)
    require(number < 2**64, f"integer out of range for {label}")
    return number


def require_fields(row, expected, label):
    for name, value in expected.items():
        require(row.get(name) == str(value), f"{label} requires {name}={value}")


def require_published(path, suffix):
    require(path.suffix == suffix and not path.with_name(path.name + ".pending").exists(),
            f"expected published {suffix} evidence without a pending sibling")


def csv_rows(path, header, limit):
    require_published(path, ".csv")
    with path.open("rb") as raw:
        require(raw.seek(0, 2) > 0, f"empty CSV {path.name}")
        raw.seek(-1, 2)
        require(raw.read(1) == b"\n", f"unterminated CSV {path.name}")
        raw.seek(0)
        rows = csv.reader(io.TextIOWrapper(raw, encoding="utf-8", newline=""), strict=True)
        require(next(rows, None) == header, f"unexpected CSV schema in {path.name}")
        for index, row in enumerate(rows, 2):
            require(index <= limit + 1, f"too many rows in {path.name}")
            require(len(row) == len(header), f"invalid CSV width on line {index} in {path.name}")
            yield row


def capture(path):
    owner = None
    events = []
    footer = {}
    frequency = None
    last_submit = last_completion = 0

    for row in csv_rows(path, TIMING_HEADER, CAPACITY + len(FOOTER_KEYS)):
        identity = {
            key: unsigned(value, key)
            for key, value in zip(TIMING_HEADER[1:5], row[1:5])
        }
        require(all(identity.values()), "offscreen owner identity has a zero field")
        if owner is None:
            owner = identity
        require(owner == identity, "offscreen rows mix owner identities")
        label = row[0]
        status, count = row[-2:]
        if label == "summary":
            require("export_end" not in footer, "offscreen summary follows export_end")
            require(not any(row[5:-2]), "offscreen summary has event fields")
            require(status in FOOTER_KEYS and status not in footer,
                    f"unexpected or duplicate offscreen summary field {status!r}")
            footer[status] = unsigned(count, status)
            continue

        require(label == "offscreen_complete" and not footer and not count,
                "invalid offscreen event or event after summary")
        epoch, frame, ordinal, submit, completion, qpc_frequency = (
            unsigned(value, key) for key, value in zip(TIMING_HEADER[5:11], row[5:11])
        )
        require(epoch == 1 and frame == ordinal == len(events) + 1,
                "offscreen device epoch changed or frame/completion ordinals are missing or out of order")
        require(row[11] == "0" and status == "s_ok",
                f"offscreen frame {frame} did not complete successfully (HRESULT={row[11]!r}, status={status!r})")
        require(row[12:14] == ["1920", "1080"], f"offscreen frame {frame} is not 1920x1080")
        if frequency is None:
            frequency = qpc_frequency
        require(qpc_frequency == frequency and frequency > 0 and
                owner["owner_start_qpc"] <= submit <= completion and
                last_submit <= submit and last_completion <= completion,
                "offscreen clock is invalid, inconsistent or nonmonotonic")
        if len(events) >= MAX_PENDING_FRAMES:
            require(events[-MAX_PENDING_FRAMES][1] <= submit, "offscreen event queue exceeds three pending frames")
        events.append((submit, completion))
        last_submit, last_completion = submit, completion

    require(footer.keys() == FOOTER_KEYS, "offscreen summary is incomplete")
    require(footer["capacity"] == CAPACITY and len(events) <= CAPACITY,
            "offscreen capture capacity is invalid")
    require(all(footer[key] == 0 for key in ("dropped", "positive", "failed", "invalid_clocks", "io_failures")),
            "offscreen capture reports dropped frames, unsuccessful completions, clock errors, or export errors")
    require(all(footer[key] == len(events) for key in ("calls", "retained", "s_ok", "export_end")),
            "offscreen summary totals do not match event rows")
    require(events, "offscreen capture has no completed frames")
    basename = "offscreen-frame-timing-{process_id}-{owner_thread_id}-{owner_session}-{owner_start_qpc}-".format(**owner)
    require(path.name in {f"{basename}{attempt}.csv" for attempt in range(16)},
            "offscreen timing filename differs from native owner identity")
    return owner, frequency, events, footer


def marker_fields(line):
    fields = {}
    for token in line.split():
        key, separator, value = token.partition("=")
        require(separator and value and key not in fields, "invalid or duplicate battle marker field")
        fields[key] = value
    return fields


def battle_workload(markers, warmup_index, profile_id, staged, complete):
    # Reuse the native fixture contracts without invoking Present or controller qualification.
    setup = sorted(item for name in WORKLOAD_MARKERS for item in markers[name])
    records = [row for _, row in setup]
    begin = r1.one(records, "RENDERED_BATTLE_DIAGNOSTIC_BEGIN ")
    start = r1.one(records, "RENDERED_BATTLE_DIAGNOSTIC_START ")
    pre = r1.one(records, "RENDERED_BATTLE_DIAGNOSTIC_PREFLIGHT_SUMMARY ")
    begin_index = markers["DIAGNOSTIC_BEGIN"][0][0]
    start_index = markers["DIAGNOSTIC_START"][0][0]
    pre_index = markers["DIAGNOSTIC_PREFLIGHT_SUMMARY"][0][0]
    require(begin_index < start_index < pre_index and setup[-1][0] < warmup_index,
            "battle workload markers are out of order")
    profile = None
    if profile_id:
        profile_index, marker = markers["BENCHMARK_PROFILE"][0]
        require(begin_index < profile_index < start_index, "battle profile marker is out of order")
        require(not any(c in marker["_line"] for c in ("'", '"')), "unexpected quoted profile field")
        profile = r1.rendered_battle_profile(marker)
        require(profile["profile_id"] == profile_id, "battle profile differs from the phase markers")
    seed = r1.rendered_battle_map(begin, start, pre, profile)
    require(start["map"] != r1.FORTRESS_MAP_BEGIN_TOKEN, "battle start requires the native relative map path")
    require_fields(start, {
        "expected_players": 8, "expected_ai": 7, "expected_teams": "4v4",
        "pacing": "render_uncapped_logic30",
    }, "battle start marker")
    require_fields(pre, {"in_game": 1, "loading": 0, "loaded_identity_valid": 1}, "battle preflight")
    crc = pre.get("map_crc", "").upper()
    size = unsigned(pre.get("map_size"), "map_size")
    require(re.fullmatch(r"[0-9A-F]{8}", crc) and size > 0, "invalid battle map identity")
    camera = r1.rendered_battle_camera(staged)
    reveal = r1.ME512_LAYOUT_EXPECTED["reveal_radius"] if profile_id == "mechanized_512" else 700
    require_fields(staged, {
        "seed": seed, "map_size": size, "local_reveal_radius": reveal,
        "frame_cap": 600, "wall_cap_ms": 180000 if profile else 45000,
    }, "battle staged marker")
    require(staged.get("map_crc", "").upper() == crc, "battle staged map CRC differs from preflight")
    require_fields(complete, {"seed": seed}, "battle completion record")
    r1.rendered_battle_layout(records, profile, pre)
    r1.rendered_battle_rosters(records, profile)
    for slot, (index, roster) in enumerate(markers["DIAGNOSTIC_ROSTER"]):
        require(pre_index < index and roster["slot"] == str(slot), "battle roster is out of order")
        require(all(0 < unsigned(value, "object ID") <= 0xffffffff for value in roster["ids"].split(",")),
                "battle roster object IDs must be positive unsigned 32-bit integers")
    if not profile:
        for row in records + [phase for _, phase in markers["BENCHMARK_PHASE"]]:
            require(not {"profile_id", "roster_contract", "phase_contract", "unit_type_sequence"} & row.keys(),
                    "named workload identity appears in a legacy battle")
    return {"seed": seed, "map": start["map"], "map_crc": crc, "map_size": size,
            "camera": camera, "total_units": profile["total_units"] if profile else 512}


def battle_samples(markers, total):
    (_, warmup), (begin_index, begin), (end_index, end) = markers["BENCHMARK_PHASE"]
    staged_index, staged = markers["DIAGNOSTIC_STAGED"][0]
    samples = markers["DIAGNOSTIC_SAMPLE"]
    # One staging sample precedes the four measured samples, including both boundaries.
    require(len(samples) == 5 and staged_index < samples[0][0] < begin_index < samples[1][0]
            and samples[-1][0] < end_index, "battle samples are missing, duplicated or out of order")
    start = unsigned(warmup.get("tick"), "warmup tick")
    require(start <= 0xffffffff, "battle warmup tick exceeds DWORD range")
    require_fields(staged, {"tick": start}, "battle staged marker")
    previous_elapsed = -1
    alive, attacks = [], []
    for offset, (_, row) in enumerate(samples):
        frame = int(warmup["frame"]) + offset * 150
        require_fields(row, {"frame": frame}, "battle sample")
        elapsed = unsigned(row.get("elapsed_ms"), "sample elapsed_ms")
        require(previous_elapsed <= elapsed < int(staged["wall_cap_ms"]),
                "battle elapsed time regressed or reached the wall cap")
        # The sampler reads GetTickCount again after staging. DWORD ticks may wrap.
        require_fields(row, {"tick": (start + elapsed) & 0xffffffff}, "battle sample")
        previous_elapsed = elapsed
        sample = r1.sparse_sample(row, frame)
        live = sample["alive0"] + sample["alive1"]
        require(max(sample["alive0"], sample["alive1"]) <= total // 2 and sample["attacking"] <= live,
                "battle sample exceeds the staged team or live unit count")
        alive.append(live)
        attacks.append(sample["attacking"] > 0)

    for phase, (_, row) in ((begin, samples[1]), (end, samples[-1])):
        require_fields(phase, {key: row[key] for key in ("tick", "alive0", "alive1", "attacking")},
                       "battle phase sample")
    # The native measurement counts losses relative to the first measured sample.
    require_fields(end, {
        "measured_attack_samples": sum(attacks[1:]),
        "measured_loss_samples": sum(count < alive[1] for count in alive[1:]),
    }, "battle stop marker")
    require_fields(markers["DIAGNOSTIC_COMPLETE"][0][1], {
        "attack_samples": sum(attacks), "loss_samples": sum(count < total for count in alive),
    }, "battle completion record")


def battle_phase(path, process_id):
    require_published(path, ".txt")
    with path.open("rb") as stream:
        report = stream.read(65537)
    require(len(report) <= 65536 and report.endswith(b"\n"), "battle report is truncated or too large")
    records = report.splitlines(keepends=True)
    footer_name, _, footer_data = records[-1].decode("utf-8").strip().partition(" ")
    require(footer_name == "RENDERED_BATTLE_DIAGNOSTIC_REPORT_WRITE", "battle report has no final publication footer")
    require_fields(marker_fields(footer_data), {
        "status": "complete", "diagnostic_exit_code": 0, "buffer_failed": 0,
        "records": len(records) - 1, "bytes": len(report) - len(records[-1]),
    }, "battle report footer")

    markers = {
        **{name: [] for name in WORKLOAD_MARKERS},
        "BENCHMARK_PHASE": [], "BENCHMARK_PROFILE": [], "DIAGNOSTIC_STAGED": [],
        "DIAGNOSTIC_SAMPLE": [], "DIAGNOSTIC_STOP": [], "DIAGNOSTIC_COMPLETE": [],
    }
    for index, raw in enumerate(records[:-1]):
        line = raw.decode("utf-8").strip()
        marker, _, data = line.partition(" ")
        require(marker.startswith("RENDERED_BATTLE_") and "_FAIL" not in marker,
                "battle report contains a failure or an unexpected marker")
        require(marker != "RENDERED_BATTLE_VISUAL_CAPTURE_ONLY", "battle report is visual capture only")
        require(marker != footer_name, "duplicate battle report publication footer")
        short_name = marker.removeprefix("RENDERED_BATTLE_")
        require(re.fullmatch(r"[A-Z0-9_]+", short_name), "invalid battle marker name")
        if short_name in WORKLOAD_MARKERS:
            # START includes a quoted map path with spaces.
            row = r1.strict_marker_fields({"_line": line}, short_name, marker + " ")
        elif short_name == "BENCHMARK_PHASE":
            require(not any(c in data for c in ("'", '"')), "unexpected quoted phase field")
            row = r1.rendered_battle_phase_fields({"_line": line}, named=bool(markers["BENCHMARK_PROFILE"]))
        elif short_name in markers:
            row = marker_fields(data)
        else:
            continue
        require("_line" not in row, "reserved battle marker field")
        markers[short_name].append((index, {**row, "_line": line}))

    phases = [row for _, row in markers["BENCHMARK_PHASE"]]
    require([row.get("phase") for row in phases] == ["warmup_begin", "measurement_begin", "measurement_stop"],
            "battle phase markers are incomplete or out of order")
    warmup, begin, end = phases
    # Validate the optional paired snapshots without using them as timing evidence.
    r1.rendered_battle_rigid_metrics(warmup, end, begin)
    warmup_index, begin_index, end_index = (index for index, _ in markers["BENCHMARK_PHASE"])
    warmup_frame, begin_frame, end_frame = (unsigned(row.get("frame"), "battle phase frame") for row in phases)
    require(begin_frame - warmup_frame == 150 and end_frame - begin_frame == 450,
            "battle phase markers must cover 150 warmup and 450 measured logic advances")
    # Native benchmark markers carry this literal even when timing comes from offscreen queries.
    require_fields(warmup, {
        "fps_source": "present_trace",
        "warmup_frames": 150, "measure_frames": 450, "logic_target_hz": 30,
        "render_pacing": "uncapped", "resolution": "1920x1080", "windowed": 1,
    }, "battle warmup marker")
    require_fields(end, {
        "complete": 1, "warmup_frames": 150, "fps_source": "present_trace",
        "requested_measure_frames": 450, "actual_measure_frames": 450,
    }, "battle stop marker")
    require(unsigned(end.get("measured_attack_samples"), "measured_attack_samples") > 0,
            "battle report contains no measured attack samples")

    staged = markers["DIAGNOSTIC_STAGED"]
    require(len(staged) == 1 and warmup_index < staged[0][0] < begin_index,
            "battle report has no staged marker between warmup and measurement")
    require_fields(staged[0][1], {"frame": warmup_frame}, "battle staged marker")
    terminal_tick = unsigned(end.get("tick"), "battle terminal tick")

    stop = markers["DIAGNOSTIC_STOP"]
    complete = markers["DIAGNOSTIC_COMPLETE"]
    require(len(stop) == len(complete) == 1 and end_index < stop[0][0] < complete[0][0] == len(records) - 2,
            "battle stop and completion records are missing or out of order")
    require_fields(stop[0][1], {
        "reason": "frame_cap", "frame": end_frame, "tick": terminal_tick,
        "alive0": unsigned(end.get("alive0"), "alive0"), "alive1": unsigned(end.get("alive1"), "alive1"),
    }, "battle stop record")
    require_fields(complete[0][1], {
        "reason": "frame_cap", "end_frame": end_frame, "engine_exit_code": 0,
        "diagnostic_exit_code": 0, "terminal_sample": "fresh_cap_sample",
    }, "battle completion record")

    profile = warmup.get("profile_id")
    contract = r1.R2_PHASE_CONTRACT if profile else None
    require(all(row.get("profile_id") == profile and row.get("phase_contract") == contract for row in phases),
            "battle phase markers mix profile identities or use an unknown phase contract")
    profile_markers = markers["BENCHMARK_PROFILE"]
    require(len(profile_markers) == (1 if profile else 0), "battle profile marker count differs from phases")
    workload = battle_workload(markers, warmup_index, profile, staged[0][1], complete[0][1])
    total = workload["total_units"]
    require_fields(staged[0][1], {"created": total}, "battle staged marker")
    require_fields(complete[0][1], {"created": total}, "battle completion record")
    battle_samples(markers, total)
    phase = phase_result("battle", process_id, phases, "qpc", profile_id=profile,
                         workload=workload, measured_logic_frames=450)
    # The producer reads each DWORD tick before its QPC; a roster walk and
    # diagnostic work may intervene. Compare elapsed times, not clock epochs,
    # using a bounded allowance for that work and GetTickCount resolution.
    frames = (warmup_frame, begin_frame, end_frame)
    ticks = [unsigned(row.get("tick"), "battle phase tick") for row in phases]
    clocks = [phase[key] for key in ("warmup_begin_qpc", "begin_qpc", "stop_qpc")]
    names = ("warmup_begin", "measurement_begin", "measurement_stop")
    frequency = phase["cpu_qpc_frequency"]
    for first, last in ((0, 1), (1, 2), (0, 2)):
        tick_ms = (ticks[last] - ticks[first]) & 0xffffffff
        elapsed_qpc = clocks[last] - clocks[first]
        difference = abs(elapsed_qpc * 1000 - tick_ms * frequency)
        require(difference <= BATTLE_QPC_TICK_TOLERANCE_MS * frequency,
                f"battle phase QPC/tick elapsed mismatch: {names[first]} to {names[last]} "
                f"exceeds {BATTLE_QPC_TICK_TOLERANCE_MS} ms")
        advances = frames[last] - frames[first]
        minimum_ms = advances * 1000 // 30 - BATTLE_LOGIC_TOLERANCE_MS
        require(tick_ms >= minimum_ms and elapsed_qpc * 1000 >= minimum_ms * frequency,
                f"battle phase faster than 30 Hz: {names[first]} to {names[last]} "
                f"requires at least {minimum_ms} ms on both clocks")
    return phase


def menu_phase(path, process_id):
    rows = [dict(zip(MENU_HEADER, row)) for row in csv_rows(path, MENU_HEADER, 4)]
    require([row["row_type"] for row in rows] ==
            ["shell_ready", "warmup_complete", "measurement_begin", "measurement_stop"],
            "menu phase markers are incomplete or out of order")
    for row in rows:
        require_fields(row, {
            "process_id": process_id, "title": "zero_hour", "game_mode": 4,
            "shell_active": 1, "main_menu_visible": 1, "actual_cap_enabled": 0,
            "effective_cap_fps": 0, "effective_cap_raw": 1000000,
            "logic_scaling_enabled": 1, "logic_limit_fps": 30,
            "actual_logic_fps": 30, "time_multiplier": 1, "time_fast": 0, "tivo_fast": 0,
            "paused": 0, "time_frozen": 0, "game_halted": 0, "replay": 0, "headless": 0,
            "windowed": 1, "renderer": "d3d11", "width": 1920, "height": 1080,
        }, "menu phase marker")
    map_hex = rows[0]["shell_map_hex"]
    map_crc = unsigned(rows[0]["shell_map_crc"], "shell_map_crc")
    require(re.fullmatch(r"(?:[0-9A-F]{2})+", map_hex) and map_crc <= 0xffffffff,
            "menu shell map identity is invalid")
    require(all(row["shell_map_hex"] == map_hex and row["shell_map_crc"] == str(map_crc) for row in rows),
            "menu shell map identity changed between markers")
    stable_settings = (
        "requested_cap_fps", "preference_cap_enabled", "limiter_enabled", "terrain_lod", "dynamic_lod",
    )
    for name in stable_settings:
        require(len({row[name] for row in rows}) == 1, f"menu marker setting changed: {name}")
    for key in ("preference_cap_enabled", "limiter_enabled", "dynamic_lod"):
        require(rows[0][key] in ("0", "1"), f"invalid menu flag: {key}")
    require(unsigned(rows[0]["terrain_lod"], "terrain_lod") <= 6, "invalid terrain LOD")
    require(unsigned(rows[0]["requested_cap_fps"], "requested_cap_fps") <= 0x7fffffff, "invalid requested cap")
    phase = phase_result("menu", process_id, (rows[0], rows[2], rows[3]), "marker_qpc")
    ready, begin, stop = (phase[key] for key in ("warmup_begin_qpc", "begin_qpc", "stop_qpc"))
    frequency = phase["cpu_qpc_frequency"]
    observed = [unsigned(row["observed_qpc"], "observed_qpc") for row in rows]
    require(observed[0] == ready and observed[1] == observed[2], "menu marker observations are inconsistent")
    for row, target, actual in zip(rows, (ready, begin, begin, stop), observed):
        require(unsigned(row["marker_qpc"], "marker_qpc") == target and
                0 <= actual - target <= frequency // 2 and
                unsigned(row["qpc_frequency"], "qpc_frequency") == frequency,
                "menu marker clock differs from its scheduled phase")
    require(begin == ready + 20 * frequency and stop == begin + 30 * frequency,
            "menu must contain its full 20 second warmup and 30 second measurement")
    frames = [unsigned(row["logic_frame"], "logic_frame") for row in rows]
    require(frames[0] < frames[1] == frames[2] < frames[3],
            "menu logic did not advance across phases")
    return phase


def phase_result(scene, process_id, markers, timestamp, **details):
    clocks = [unsigned(row.get(timestamp), timestamp) for row in markers]
    frequencies = [unsigned(row.get("qpc_frequency"), "qpc_frequency") for row in markers]
    require(0 < clocks[0] < clocks[1] < clocks[2] and len(set(frequencies)) == 1 and frequencies[0] > 0,
            f"{scene} phase clock is invalid or inconsistent")
    return {
        "scene": scene, "process_id": process_id,
        "warmup_begin_qpc": clocks[0], "begin_qpc": clocks[1], "stop_qpc": clocks[2],
        "cpu_qpc_frequency": frequencies[0], "duration_seconds": (clocks[2] - clocks[1]) / frequencies[0],
        **details,
    }


def read_phase(path):
    menu = re.fullmatch(r"AnimatedMenuBenchmark-markers-([1-9][0-9]*)\.csv", path.name)
    if menu:
        return menu_phase(path, unsigned(menu[1], "menu process ID"))
    battle = re.fullmatch(r"RenderedBattleDiagnostic-([1-9][0-9]*)-.+\.txt", path.name)
    require(battle, "expected the original menu marker or battle report filename with game PID")
    try:
        return battle_phase(path, unsigned(battle[1], "battle process ID"))
    except r1.Reject as error:
        raise ValueError(str(error)) from error


def frame_integrity(path, process_id, exported_frames):
    try:
        rows = list(csv_rows(path, FRAME_INTEGRITY_HEADER, 1))
        require(len(rows) == 1, "frame integrity CSV must contain exactly one receipt row")
        receipt = {
            name: value if name == "mode" else unsigned(value, f"frame integrity {name}")
            for name, value in zip(FRAME_INTEGRITY_HEADER, rows[0])
        }
    except (OSError, ValueError, csv.Error) as error:
        return {"valid": False, "issues": [str(error)], "receipt": None}

    issues = []
    if receipt["pid"] != process_id or receipt["mode"] != "offscreen":
        issues.append(f"receipt must identify offscreen game PID {process_id}")
    if receipt["failed_begins"]:
        issues.append(f"receipt reports {receipt['failed_begins']} failed frame begins")
    for name in ("requested", "submitted", "terminal", "successful"):
        if receipt[name] != exported_frames:
            issues.append(f"receipt {name} count {receipt[name]} differs from {exported_frames} exported frames")
    return {"valid": not issues, "issues": issues, "receipt": receipt}


def summarize(name, ticks, phase, issues):
    begin, stop, frequency = (phase[key] for key in ("begin_qpc", "stop_qpc", "cpu_qpc_frequency"))
    measured = [tick for tick in ticks if begin <= tick < stop]
    leading_ticks = trailing_ticks = None
    gaps = sorted(b - a for a, b in zip(measured, measured[1:]))
    counts = {
        threshold: sum(gap * 1000 > threshold * frequency for gap in gaps)
        for threshold in (100, 250, GAP_LIMIT_MS)
    }
    if not measured:
        issues.append(f"{name}: no events in the measurement interval")
    else:
        leading_ticks = measured[0] - begin
        trailing_ticks = stop - measured[-1]
        if leading_ticks * 1000 > GAP_LIMIT_MS * frequency:
            issues.append(f"{name}: leading gap exceeds {GAP_LIMIT_MS} ms")
        if trailing_ticks * 1000 > GAP_LIMIT_MS * frequency:
            issues.append(f"{name}: trailing gap exceeds {GAP_LIMIT_MS} ms")
        if counts[GAP_LIMIT_MS]:
            issues.append(f"{name}: {counts[GAP_LIMIT_MS]} interframe gap(s) exceed {GAP_LIMIT_MS} ms")

    def milliseconds(ticks):
        return ticks * 1000 / frequency if ticks is not None else None

    def percentile(rank):
        # The nearest rank is a one-based index into the sorted gaps.
        return milliseconds(gaps[(rank * len(gaps) + 99) // 100 - 1]) if gaps else None

    return {
        "count": len(measured), "frames_per_second": len(measured) / phase["duration_seconds"],
        "leading_gap_ms": milliseconds(leading_ticks), "trailing_gap_ms": milliseconds(trailing_ticks),
        "max_interframe_gap_ms": milliseconds(gaps[-1]) if gaps else None,
        "interframe_gap_p50_ms": percentile(50),
        "interframe_gap_p95_ms": percentile(95),
        "interframe_gap_p99_ms": percentile(99),
        **{f"interframe_gaps_over_{threshold}ms": count for threshold, count in counts.items()},
    }


def analyze(timing_path, phase_path, integrity_path=None):
    phase = read_phase(phase_path)
    owner, frequency, events, footer = capture(timing_path)
    require(owner["process_id"] == phase["process_id"], "offscreen and phase game PIDs differ")
    require(frequency == phase["cpu_qpc_frequency"], "offscreen and phase clock frequencies differ")
    require(owner["owner_start_qpc"] <= phase["warmup_begin_qpc"], "offscreen owner started after phase warmup")
    process_id = owner["process_id"]
    if integrity_path is None:
        integrity_path = phase_path.with_name(f"RenderFrameIntegrity-{process_id}.csv")
    integrity = frame_integrity(integrity_path, process_id, len(events))
    pacing_issues = []
    # The battle requests shutdown at the stop marker. Allow in-flight
    # submissions, and use the final submission to bound a uniform shift
    # in all three phase clocks. Menus deliberately keep rendering longer.
    if (phase["scene"] == "battle" and
            (events[-1][0] - phase["stop_qpc"]) * 1000 > GAP_LIMIT_MS * frequency):
        pacing_issues.append(f"submission: battle ran more than {GAP_LIMIT_MS} ms past the stop marker")
    submission = summarize("submission", (event[0] for event in events), phase, pacing_issues)
    completion = summarize("gpu_completion_observation", (event[1] for event in events), phase, pacing_issues)
    return {
        "schema": SCHEMA, "scope": SCOPE, "valid": integrity["valid"] and not pacing_issues,
        "issues": pacing_issues + [f"frame integrity: {issue}" for issue in integrity["issues"]],
        "mode": "offscreen_hardware", "native_present": False, "resolution": [1920, 1080],
        "phase": phase, "owner": owner, "capture_counters": footer,
        "frame_integrity": integrity, "pacing_valid": not pacing_issues, "pacing_issues": pacing_issues,
        "submission": submission, "gpu_completion_observation": completion,
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("timing_csv", type=Path, help="published offscreen-frame-timing CSV")
    parser.add_argument("phase_log", type=Path, help="native menu marker CSV or battle report TXT")
    parser.add_argument("--integrity-csv", type=Path, help="frame integrity CSV (default: beside phase log)")
    args = parser.parse_args(argv)
    try:
        result = analyze(args.timing_csv, args.phase_log, args.integrity_csv)
    except (OSError, ValueError, csv.Error) as error:
        result = {"schema": SCHEMA, "scope": SCOPE, "valid": False, "issues": [str(error)]}
    print(json.dumps(result, indent=2, allow_nan=False))
    return 0 if result["valid"] else 1


if __name__ == "__main__":
    sys.exit(main())
