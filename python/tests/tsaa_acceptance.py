"""Analyze native TSAA capture artifacts; never synthesize images or GPU timings."""

import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
import re
import statistics
import sys


SCENARIOS = ("static", "camera_pan", "rigid", "skinned", "disocclusion", "cut")
STAT_FIELDS = ("historyBytes", "historySlots", "snapshotBytes", "phase", "resetReason",
               "historyBudgetBytes", "snapshotBudgetBytes")
HIGH_WATER_FIELDS = ("historyBytesHighWater", "historySlotsHighWater", "snapshotBytesHighWater")
LOGICAL_BUDGETS = {"historyBudgetBytes": 512 * 1024 * 1024, "snapshotBudgetBytes": 64 * 1024 * 1024}
STAT_INTEGERS = ("frame", "sequence", "view", "width", "height", "weight_sum", "motion_sum", *STAT_FIELDS,
                 *(f"reason_{reason}" for reason in range(9)))
STRESS_CONFIGURATION = {
    "protocol": "2", "validation": "enabled", "statistics": "every 128 completed frames", "inflight": "2",
    "submission": "wait for each GPU completion", "transient_pool_budget_bytes": str(256 * 1024 * 1024),
    "logical_high_water_scope": "renderer_lifetime_including_reset_and_failed_candidates",
    "stop_policy": "complete_128_frame_sample_cycle",
    "validation_error_policy": "fail_on_error_or_corruption",
    "validation_lifecycle_audit": "external_process_log",
}
STRESS_BACKENDS = {"vk_dynamic": (0, "vulkan_layer_and_process_log", "external_process_log"),
                   "vk_renderpass": (1, "vulkan_layer_and_process_log", "external_process_log"),
                   "dx12": (2, "d3d12_info_queue1_callback", "workload_and_renderer_shutdown")}


def read_configuration(directory, failures):
    path = directory / "configuration.txt"
    if not path.is_file():
        failures.append(f"Missing {path}")
        return {}
    return dict(line.split("=", 1) for line in path.read_text(encoding="utf-8").splitlines() if "=" in line)


def check_configuration(configuration, expected, failures, label):
    for name, value in expected.items():
        if configuration.get(name) != value:
            failures.append(f"{label} requires {name}={value}, found {configuration.get(name)!r}")


def quality_configuration(directory, failures):
    configuration = read_configuration(directory, failures)
    expected = {"protocol": "2", "resolution": "320x180", "reference_domain": "linear_hdr_before_tonemap",
                "reference_scale": "4", "reference_source_view": "2", "reference_output_viewport": "3",
                "reference_output_has_scene_view": "false", "reference_intermediate": "RGBA32_SFLOAT",
                "tone_map": "REINHARD", "exposure": "0", "reference_display_encoding": "sRGB to RGBA8_UNORM",
                "warm": "16", "measured": "32", "sharpen": "0"}
    check_configuration(configuration, expected, failures, "Quality protocol 2")
    return configuration


def memory_configuration(directory, failures):
    configuration = read_configuration(directory, failures)
    expected = {"dx12": "ID3D12Device.GetAdapterLuid/native IDXGIAdapter",
                "vk_dynamic": "VkPhysicalDeviceIDProperties.deviceLUID/EnumAdapterByLuid",
                "vk_renderpass": "VkPhysicalDeviceIDProperties.deviceLUID/EnumAdapterByLuid"}
    backend = configuration.get("backend")
    if backend not in expected:
        failures.append("Memory evidence requires a supported Windows native backend identity")
    if not configuration.get("device", "").strip():
        failures.append("Missing native device identity")
    if not configuration.get("adapter_identity_source") or configuration.get("adapter_identity_source") != expected.get(backend):
        failures.append("Memory adapter identity must come from the renderer's actual native device")
    for name, pattern, lower, upper in (("adapter_luid_high", r"-?[0-9]{1,10}", -(1 << 31), 1 << 31),
                                       ("adapter_luid_low", r"[0-9]{1,10}", 0, 1 << 32),
                                       ("adapter_node_index", r"[0-9]{1,2}", 0, 32)):
        value = configuration.get(name, "")
        if not re.fullmatch(pattern, value) or not lower <= int(value) < upper:
            failures.append(f"Invalid or missing native memory adapter identity field: {name}")
    if backend == "dx12" and configuration.get("adapter_node_index") != "0":
        failures.append("DX12 memory evidence requires the fixture's single native adapter node 0")
    return configuration


def stress_configuration(directory, failures):
    configuration = memory_configuration(directory, failures)
    check_configuration(configuration, STRESS_CONFIGURATION, failures, "Stress protocol")
    backend = STRESS_BACKENDS.get(configuration.get("backend"))
    if not backend or configuration.get("validation_probe") != backend[1]:
        failures.append("Stress validation_probe must identify the actual backend's native validation capture")
    if not backend or configuration.get("validation_capture_scope") != backend[2]:
        failures.append("Stress validation_capture_scope does not match the actual backend's native validation capture")
    return configuration


def gtest_xml_attributes(text):
    attributes = {}
    while text.strip():
        field = re.match(r'\s+([A-Za-z_][A-Za-z0-9_.:-]*)\s*=\s*"([^"<>]*)"', text)
        if not field or field[1] in attributes or re.search(r'&(?!amp;|lt;|gt;|quot;|apos;|#[0-9]+;|#x[0-9A-Fa-f]+;)', field[2]):
            return None
        attributes[field[1]] = field[2]
        text = text[field.end():]
    return attributes


def stress_native_audit(directory, configuration, failures):
    audit = {"scope": "complete native process log and single-test gtest XML", "files": {}, "warnings": [], "errors": []}
    files = {}
    for name in ("native.log", "native.xml"):
        path = directory / name
        if not path.is_file():
            failures.append(f"Missing raw native evidence: {path}")
            continue
        content = path.read_bytes()
        audit["files"][name] = {"bytes": len(content), "sha256": hashlib.sha256(content).hexdigest()}
        files[name] = content.decode("utf-8-sig", errors="replace")
    backend = STRESS_BACKENDS.get(configuration.get("backend"))
    if not backend:
        return audit
    parameter = str(backend[0])
    test_name = f"Windows/TsaaAcceptance.LongStress/{parameter}"
    if "native.xml" in files:
        # Successful single-test gtest output has one suite and one empty testcase; reject every other shape.
        xml = re.fullmatch(r'\s*(?:<\?xml\s+version="1\.0"(?:\s+encoding="UTF-8")?\s*\?>\s*)?'
                           r'<testsuites(?P<root>\s[^<>]*?)>\s*<testsuite(?P<suite>\s[^<>]*?)>\s*'
                           r'<testcase(?P<case>\s[^<>]*?)/>\s*</testsuite>\s*</testsuites>\s*', files["native.xml"])
        attributes = {name: gtest_xml_attributes(xml[name]) for name in ("root", "suite", "case")} if xml else {}
        if not attributes or any(value is None for value in attributes.values()):
            failures.append("Native XML must contain exactly one successful LongStress testcase with valid attributes")
        else:
            root, suite, case = (attributes[name] for name in ("root", "suite", "case"))
            for label, values in (("root", root), ("suite", suite)):
                if values.get("tests") != "1" or any(values.get(name) != "0" for name in ("failures", "errors", "disabled")) or values.get("skipped", "0") != "0":
                    failures.append(f"Native XML {label} must report one test and no failures/errors/skipped/disabled")
            if suite.get("name") != "Windows/TsaaAcceptance" or case.get("classname") != "Windows/TsaaAcceptance" or case.get("name") != f"LongStress/{parameter}" or case.get("value_param") != parameter:
                failures.append("Native XML LongStress backend identity does not match configuration")
            if case.get("status") != "run" or case.get("result") != "completed":
                failures.append("Native XML LongStress testcase did not run to completion")
            duration = case.get("time", "")
            if not re.fullmatch(r"[0-9]+(?:\.[0-9]+)?", duration) or not math.isfinite(float(duration)):
                failures.append("Native XML LongStress duration is missing or invalid")
            else:
                audit["native_test_seconds"] = float(duration)
            audit["testcase"] = case
    if "native.log" in files:
        log = files["native.log"].replace("\r\n", "\n")
        lines = log.splitlines()
        audit["warnings"] = [{"line": index, "message": line} for index, line in enumerate(lines, 1)
                              if re.search(r"\[\s*WARN(?:ING)?\s*\]", line, re.IGNORECASE)]
        audit["errors"] = [{"line": index, "message": line} for index, line in enumerate(lines, 1)
                            if re.search(r"\[\s*(?:ERROR|FATAL)\s*\]|\bvalidation\b[^\r\n]*\berror\b", line, re.IGNORECASE)]
        if audit["errors"]:
            failures.append(f"Raw native process log contains {len(audit['errors'])} error/fatal diagnostics")
        runs = re.findall(r"^\[\s*RUN\s*\]\s+(\S+)", log, re.MULTILINE)
        completed = re.findall(r"^\[\s*OK\s*\]\s+(\S+)", log, re.MULTILINE)
        if runs != [test_name] or completed != [test_name] or not re.search(r"^\[\s*PASSED\s*\]\s+1 test\.$", log, re.MULTILINE):
            failures.append("Raw native log must show exactly the matching completed LongStress test and final one-test PASS")
        if configuration["backend"].startswith("vk_"):
            for required in ("enabled instance layer: VK_LAYER_KHRONOS_validation", "debug messenger created"):
                if required not in log:
                    failures.append(f"Missing actual Vulkan validation evidence: {required}")
            if re.search(r"validation layer[^\r\n]*not available|debug utilities disabled|failed to setup debug messenger", log, re.IGNORECASE):
                failures.append("Raw Vulkan log reports unavailable validation layer/debug utilities/messenger")
        elif "D3D12 debug layer enabled" not in log or "failed to enable D3D12 debug layer" in log:
            failures.append("Raw DX12 log does not establish an enabled native debug layer")
    audit["warning_count"] = len(audit["warnings"])
    audit["error_count"] = len(audit["errors"])
    return audit


def read_csv(path, failures):
    if not path.is_file():
        failures.append(f"Missing {path}")
        return []
    with path.open(newline="", encoding="utf-8") as source:
        return list(csv.DictReader(source))


def read_numeric_csv(path, failures, integers=(), numbers=()):
    valid = []
    for ordinal, row in enumerate(read_csv(path, failures)):
        invalid = []
        for name in integers:
            value = row.get(name)
            if not isinstance(value, str) or not re.fullmatch(r"[0-9]{1,20}", value) or int(value) > (1 << 64) - 1:
                invalid.append(name)
        for name in numbers:
            value = row.get(name)
            if not isinstance(value, str) or not re.fullmatch(r"[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?", value) or not math.isfinite(float(value)):
                invalid.append(name)
        if invalid:
            failures.append(f"Invalid or missing numeric fields in {path.name} row {ordinal}: {', '.join(invalid)}")
        else:
            valid.append(row)
    return valid


def read_ppm(path, failures):
    if not path.is_file():
        failures.append(f"Missing {path}")
        return None
    with path.open("rb") as source:
        magic, dimensions, maximum = source.readline(), source.readline(), source.readline()
        fields = dimensions.split()
        if magic != b"P6\n" or maximum != b"255\n" or len(fields) != 2 or not all(x.isdigit() for x in fields):
            failures.append(f"Invalid native P6 header: {path}")
            return None
        width, height = map(int, fields)
        data = source.read()
    if width != 320 or height != 180 or len(data) != width * height * 3:
        failures.append(f"Unexpected dimensions/payload: {path}")
        return None
    return width, height, data


def edge_pixels(image, width, height):
    edges = bytearray(width * height)
    for y in range(height - 1):
        for x in range(width - 1):
            p = y * width + x
            offset = p * 3
            if any(abs(image[offset + c] - image[offset + delta + c]) >= 8
                   for delta in (3, width * 3) for c in range(3)):
                for yy in range(max(0, y - 1), min(height, y + 2)):
                    for xx in range(max(0, x - 1), min(width, x + 2)):
                        edges[yy * width + xx] = 1
    return [p for p, enabled in enumerate(edges) if enabled]


def rmse(values, pixels=None):
    if pixels is None:
        return math.sqrt(sum(v * v for v in values) / len(values))
    return math.sqrt(sum(values[p * 3 + c] ** 2 for p in pixels for c in range(3)) / (len(pixels) * 3))


def mae(values, pixels=None):
    if pixels is None:
        return sum(abs(v) for v in values) / len(values)
    return sum(abs(values[p * 3 + c]) for p in pixels for c in range(3)) / (len(pixels) * 3)


def rectangle(width, height, x0, y0, x1, y1):
    return [y * width + x for y in range(max(0, y0), min(height, y1))
            for x in range(max(0, x0), min(width, x1))]


def average(rows, name):
    values = [row[name] for row in rows if row[name] is not None]
    return statistics.mean(values) if values else None


def check_statistics(rows, failures, require_high_water=False):
    peaks = {name: 0 for name in STAT_FIELDS[:3]}
    high_water = None
    by_sequence = {}
    for row in rows:
        pixels = int(row["width"]) * int(row["height"])
        if pixels <= 0 or any(int(row[name]) > pixels * 255 for name in ("weight_sum", "motion_sum")):
            failures.append(f"Invalid statistics extent/channel sums at sequence {row['sequence']}")
        if sum(int(row[f"reason_{reason}"]) for reason in range(9)) != pixels:
            failures.append(f"Histogram pixel count mismatch at sequence {row['sequence']}")
        for name, required in LOGICAL_BUDGETS.items():
            if int(row[name]) != required:
                failures.append(f"{name} must equal {required} at sequence {row['sequence']}")
        for name, limit in (("historyBytes", "historyBudgetBytes"), ("snapshotBytes", "snapshotBudgetBytes")):
            if int(row[name]) > LOGICAL_BUDGETS[limit]:
                failures.append(f"{name} exceeds {limit} at sequence {row['sequence']}")
        for name in peaks:
            peaks[name] = max(peaks[name], int(row[name]))
        present = [name in row and str(row[name]).isdigit() for name in HIGH_WATER_FIELDS]
        if not all(present):
            if require_high_water or any(present):
                failures.append(f"Missing complete measured logical high-water fields at sequence {row['sequence']}")
            continue
        if high_water is None:
            high_water = {name: 0 for name in HIGH_WATER_FIELDS}
        sequence_values = by_sequence.setdefault(int(row["sequence"]), [])
        values = {name: int(row[name]) for name in HIGH_WATER_FIELDS}
        sequence_values.append(values)
        for current, peak in zip(STAT_FIELDS[:3], HIGH_WATER_FIELDS):
            if values[peak] < int(row[current]):
                failures.append(f"{peak} is below current allocation at sequence {row['sequence']}")
            high_water[peak] = max(high_water[peak], values[peak])
        for peak, budget in (("historyBytesHighWater", "historyBudgetBytes"), ("snapshotBytesHighWater", "snapshotBudgetBytes")):
            if values[peak] > LOGICAL_BUDGETS[budget]:
                failures.append(f"{peak} exceeds {budget} at sequence {row['sequence']}")
    previous = {name: 0 for name in HIGH_WATER_FIELDS}
    for sequence, values in sorted(by_sequence.items()):
        for name in HIGH_WATER_FIELDS:
            if min(row[name] for row in values) < previous[name]:
                failures.append(f"{name} regressed between completed sequences at {sequence}")
            previous[name] = max(row[name] for row in values)
    return peaks, high_water


def quality(directory):
    failures = []
    configuration = quality_configuration(directory, failures)
    if failures:
        return {"protocol": 2, "kind": "quality", "configuration": configuration, "failures": failures}
    manifest = read_numeric_csv(directory / "frames.csv", failures, ("frame", "sequence"))
    raw_statistics = read_numeric_csv(directory / "statistics.csv", failures, STAT_INTEGERS)
    peaks, high_water = check_statistics(raw_statistics, failures)
    if len(manifest) != 192 or len(raw_statistics) != 192:
        failures.append("Expected 6 scenarios x 32 measured frames and matching statistics")
    stat_by_frame = {(row["scenario"], int(row["frame"])): row for row in raw_statistics}
    measurements = []
    previous = {}
    for row in manifest:
        scenario, frame = row["scenario"], int(row["frame"])
        triplet = [read_ppm(directory / row[mode], failures) for mode in ("none", "tsaa", "reference")]
        if any(image is None for image in triplet):
            continue
        width, height, reference = triplet[2]
        mask = edge_pixels(reference, width, height)
        if len(mask) < 64 or max(reference) - min(reference) < 30:
            failures.append(f"Insufficient rendered contrast/edges: {scenario} frame {frame}")
            continue
        stat = stat_by_frame.get((scenario, frame))
        if stat is None or stat["sequence"] != row["sequence"] or int(stat["view"]) != 1:
            failures.append(f"Missing same-frame TSAA statistics: {scenario} frame {frame}")
        if scenario == "cut" and frame == 0 and (stat is None or int(stat["weight_sum"]) != 0):
            failures.append("Cut first frame contributed historical color")
        metal = rectangle(width, height, 193, 13, 302, 87)
        revealed = []
        if scenario == "disocclusion":
            # The occluder moves +4 target pixels; omit either boundary pixel.
            previous_left = (-.55 + (frame + 15) * 8 / width - .32 + 1) * width / 2
            current_left = previous_left + 4
            revealed = rectangle(width, height, math.ceil(previous_left) + 1, 4, math.floor(current_left) - 1, 168)
        residuals = {}
        for mode, image in zip(("none", "tsaa"), triplet[:2]):
            residual = [(value - expected) / 255 for value, expected in zip(image[2], reference)]
            residuals[mode] = residual
            temporal, metal_temporal = None, None
            prior = previous.get((scenario, mode))
            if prior is not None:
                delta = [current - old for current, old in zip(residual, prior)]
                temporal = rmse(delta, mask)
                metal_temporal = rmse(delta, metal)
            measurements.append({"scenario": scenario, "frame": frame, "sequence": int(row["sequence"]), "mode": mode,
                                 "rmse": rmse(residual), "mae": mae(residual), "edge_rmse": rmse(residual, mask),
                                 "edge_pixels": len(mask), "temporal_residual": temporal,
                                 "metal_rmse": rmse(residual, metal), "metal_temporal_residual": metal_temporal,
                                 "revealed_mae": mae(residual, revealed) if revealed else None,
                                 "revealed_pixels": len(revealed)})
        for mode, residual in residuals.items():
            previous[scenario, mode] = residual
    aggregates = {}
    metric_names = ("rmse", "mae", "edge_rmse", "temporal_residual", "metal_rmse", "metal_temporal_residual", "revealed_mae")
    for scenario in SCENARIOS:
        aggregates[scenario] = {}
        for mode in ("none", "tsaa"):
            rows = [row for row in measurements if row["scenario"] == scenario and row["mode"] == mode]
            if sorted(row["frame"] for row in rows) != list(range(32)):
                failures.append(f"Incomplete or duplicate frames: {scenario}/{mode}")
            aggregates[scenario][mode] = {name: average(rows, name) for name in metric_names}
    gates = []

    def gate(scenario, metric, factor, allowance, absolute=None):
        none = aggregates[scenario]["none"][metric]
        tsaa = aggregates[scenario]["tsaa"][metric]
        limit = none * factor + allowance if none is not None else None
        if absolute is not None and limit is not None:
            limit = min(absolute, limit)
        passed = tsaa is not None and limit is not None and tsaa <= limit
        gates.append({"scenario": scenario, "metric": metric, "none": none, "tsaa": tsaa, "limit": limit, "passed": passed})
        if not passed:
            failures.append(f"Quality gate failed: {scenario}/{metric}: TSAA={tsaa}, limit={limit}, None={none}")

    gate("static", "edge_rmse", .95, 1 / 255)
    gate("camera_pan", "edge_rmse", 1.05, 1 / 255)
    gate("camera_pan", "temporal_residual", 1.05, 1 / 255)
    gate("rigid", "edge_rmse", 1.15, 2 / 255)
    gate("skinned", "edge_rmse", 1.15, 2 / 255)
    gate("disocclusion", "revealed_mae", 1, .03, .06)
    if measurements:
        with (directory / "metrics.csv").open("w", newline="", encoding="utf-8") as output:
            writer = csv.DictWriter(output, fieldnames=list(measurements[0]))
            writer.writeheader()
            writer.writerows(measurements)
    return {"protocol": 2, "kind": "quality", "configuration": configuration,
            "reference": "real GPU None HDR 1280x720, linear-HDR 4x4 box, production ToneMap.slang",
            "aggregates": aggregates, "gates": gates, "sampled_logical_pool_peaks": peaks,
            "measured_logical_high_water": high_water, "failures": failures}


def percentile(values, fraction):
    return sorted(values)[max(0, math.ceil(len(values) * fraction) - 1)]


def performance(directory):
    failures = []
    configuration = memory_configuration(directory, failures)
    rows = read_numeric_csv(directory / "samples.csv", failures,
                            ("width", "height", "frame", "transient_pool_bytes", "query_bytes"), ("milliseconds",))
    memory = read_numeric_csv(directory / "memory.csv", failures,
                              ("width", "height", "sequence", "local_current_bytes", "nonlocal_current_bytes", "private_bytes"))
    raw_statistics = read_numeric_csv(directory / "statistics.csv", failures, STAT_INTEGERS)
    logical_peaks, high_water = check_statistics(raw_statistics, failures, require_high_water=True)
    if configuration.get("logical_high_water_scope") != "renderer_lifetime_including_reset_and_failed_candidates":
        failures.append("Performance requires renderer-lifetime logical high-water accounting")
    if configuration.get("transient_pool_budget_bytes") != str(512 * 1024 * 1024):
        failures.append("Performance requires its explicit 512 MiB transient pool configuration")
    groups = {}
    transient_peak, query_peak = 0, 0
    for row in rows:
        key = int(row["width"]), int(row["height"]), row["mode"], row["pass"]
        value = float(row["milliseconds"])
        if not math.isfinite(value) or value < 0 or (row["pass"] == "total" and value == 0):
            failures.append(f"Invalid GPU timestamp at {key}")
            continue
        groups.setdefault(key, []).append((int(row["frame"]), value))
        transient_peak = max(transient_peak, int(row["transient_pool_bytes"]))
        query_peak = max(query_peak, int(row["query_bytes"]))
        if row["mode"].startswith("none") and row["pass"].startswith("scene.tsaa."):
            failures.append("None included a TSAA pass")
        if row["pass"] == "scene.tsaa.statistics":
            failures.append("Performance capture included diagnostic readback")
    aggregates = []
    totals = {}
    for key, samples in sorted(groups.items()):
        width, height, mode, label = key
        if sorted(frame for frame, _ in samples) != list(range(120)):
            failures.append(f"Expected 120 unique samples for {key}")
        values = [value for _, value in samples]
        result = {"width": width, "height": height, "mode": mode, "pass": label, "count": len(values),
                  "median_ms": percentile(values, .5), "p95_ms": percentile(values, .95)}
        aggregates.append(result)
        if label == "total":
            totals[width, height, mode] = result
    deltas = []
    modes = ("none", "tsaa", "none_outline", "tsaa_outline")
    for width, height in ((1920, 1080), (2560, 1440), (3840, 2160)):
        for mode in modes:
            expected = []
            if mode.startswith("tsaa"):
                expected += ["scene.tsaa.motion", "scene.tsaa.resolve", "scene.tsaa.depth", "scene.tsaa.reactive.clear"]
            if mode.endswith("outline"):
                expected += ["scene.highlight.mask", "scene.highlight.outline"]
            if mode == "tsaa_outline":
                expected += ["scene.tsaa.overlay.depth"]
            for label in ("total", *expected):
                if (width, height, mode, label) not in groups:
                    failures.append(f"Missing {mode}/{label} at {width}x{height}")
            points = [row for row in memory if int(row["width"]) == width and int(row["height"]) == height and row["mode"] == mode]
            if sorted(row["phase"] for row in points) != ["after", "before"]:
                failures.append(f"Missing unique before/after memory samples: {width}x{height}/{mode}")
            for row in points:
                if int(row["private_bytes"]) <= 0:
                    failures.append("Invalid process PrivateBytes measurement")
                logical_names = ("history_bytes", "history_slots", "snapshot_bytes", "history_bytes_high_water",
                                 "history_slots_high_water", "snapshot_bytes_high_water")
                if mode.startswith("tsaa") and any(not row.get(name, "").isdigit() for name in logical_names):
                    failures.append("Missing current and measured high-water logical TSAA storage")
                elif mode.startswith("tsaa"):
                    for current, peak in zip(logical_names[:3], logical_names[3:]):
                        if int(row[peak]) < int(row[current]) or int(row[current]) <= 0:
                            failures.append(f"Invalid logical memory sample {current}/{peak}")
                    matching = [stat for stat in raw_statistics if stat["sequence"] == row["sequence"]]
                    if len(matching) != 1 or any(row[column] != matching[0].get(field) for column, field in
                                                zip(logical_names, (*STAT_FIELDS[:3], *HIGH_WATER_FIELDS))):
                        failures.append("Memory logical fields do not match same-sequence completion statistics")
                if mode.startswith("none") and any(row.get(name) for name in logical_names):
                    failures.append("None incorrectly claims TSAA history statistics")
        for before, after in (("none", "tsaa"), ("none_outline", "tsaa_outline"), ("none", "none_outline"), ("tsaa", "tsaa_outline")):
            base, candidate = totals.get((width, height, before)), totals.get((width, height, after))
            if base is None or candidate is None:
                continue
            deltas.append({"width": width, "height": height, "comparison": f"{after} minus {before}",
                           "median_ms": candidate["median_ms"] - base["median_ms"], "p95_ms": candidate["p95_ms"] - base["p95_ms"]})
    if len(raw_statistics) != 12:
        failures.append("Expected 12 measured TSAA before/after statistics entries")
    if transient_peak > 512 * 1024 * 1024:
        failures.append("Performance transient pool exceeds its explicit 512 MiB budget")
    process_peaks = {name: max((int(row[name]) for row in memory), default=0)
                     for name in ("local_current_bytes", "nonlocal_current_bytes", "private_bytes")}
    return {"protocol": 1, "kind": "performance", "aggregates": aggregates, "deltas": deltas,
            "configuration": configuration,
            "peak_transient_pool_bytes": transient_peak, "peak_query_bytes": query_peak,
            "configured_transient_pool_budget_bytes": 512 * 1024 * 1024,
            "memory_samples": memory, "sampled_process_memory_peaks": process_peaks,
            "sampled_logical_pool_peaks": logical_peaks, "measured_logical_high_water": high_water,
            "logical_high_water_scope": "renderer lifetime, including every allocation growth and failed candidate; survives Reset; not per mode",
            "memory_scope": "DXGI current-process local/nonlocal usage, including diagnostic caches; not TSAA-exclusive physical residency",
            "none_history_statistics": "unavailable: inactive TSAA does not execute its diagnostic pass", "failures": failures}


def stress(directory, require_long):
    failures = []
    configuration = stress_configuration(directory, failures)
    native_audit = stress_native_audit(directory, configuration, failures)
    summary_path = directory / "summary.json"
    if not summary_path.is_file():
        return {"protocol": 2, "kind": "stress", "configuration": configuration, "failures": [*failures, f"Missing {summary_path}"]}
    summary = json.loads(summary_path.read_text(encoding="utf-8"))
    if not isinstance(summary, dict):
        return {"protocol": 2, "kind": "stress", "configuration": configuration, "failures": [*failures, "Invalid stress summary object"]}
    integer_fields = ("protocol", "requested_seconds", "frames", "final_sample_frame", "failures", "peak_transient_pool_bytes",
                      "peak_query_bytes", "sampled_peak_local_current_bytes", "sampled_peak_nonlocal_current_bytes",
                      "completed_sequences", "submitted_sequences")
    if configuration.get("backend") == "dx12":
        integer_fields += ("validation_errors", "validation_warnings", "validation_capture_failures",
                           "validation_filtered_messages_baseline", "validation_filtered_messages", "validation_storage_discarded_messages")
    number_fields = ("elapsed_seconds", "overshoot_seconds", "private_median_growth_bytes")
    invalid = [name for name in integer_fields if type(summary.get(name)) is not int or not 0 <= summary[name] < (1 << 64)]
    invalid += [name for name in number_fields if type(summary.get(name)) not in (int, float) or not math.isfinite(summary[name])]
    invalid += [name for name in ("stopped", "long_stress_eligible", "validation_active") if type(summary.get(name)) is not bool]
    if invalid:
        failures.append(f"Invalid or missing stress summary fields: {', '.join(invalid)}")
        return {"protocol": 2, "kind": "stress", "configuration": configuration, "failures": failures}
    samples = read_numeric_csv(directory / "samples.csv", failures,
                               ("frames", "failures", "private_bytes", "local_current_bytes", "nonlocal_current_bytes",
                                "transient_pool_bytes", "query_bytes"), ("elapsed_seconds",))
    raw_statistics = read_numeric_csv(directory / "statistics.csv", failures, STAT_INTEGERS)
    peaks, high_water = check_statistics(raw_statistics, failures, require_high_water=True)
    if summary["protocol"] != 2 or not 0 < summary["requested_seconds"] <= 86400:
        failures.append("Invalid stress protocol or requested duration")
    eligible = summary["requested_seconds"] >= 1800 and summary["elapsed_seconds"] >= 1800
    if summary["long_stress_eligible"] != eligible:
        failures.append("Stress summary eligibility disagrees with measured duration")
    if require_long and not eligible:
        failures.append("Run is a smoke only: long stress requires at least 1800 seconds")
    if summary["failures"] or not summary["stopped"] or summary["completed_sequences"] != summary["submitted_sequences"]:
        failures.append("Stress had failure, missing unique completion, or missing stopped acknowledgement")
    if not summary["validation_active"] or (configuration.get("backend") == "dx12" and
                                             (summary["validation_errors"] or summary["validation_capture_failures"])):
        failures.append("Stress requires active native validation, zero validation errors and zero validation capture failures")
    if native_audit.get("native_test_seconds", 0) + .01 < summary["elapsed_seconds"]:
        failures.append("Native test duration does not cover the declared stress workload duration")
    if eligible and summary["private_median_growth_bytes"] > 64 * 1024 * 1024:
        failures.append("PrivateBytes median growth exceeds 64 MiB")
    if summary["peak_transient_pool_bytes"] > 256 * 1024 * 1024:
        failures.append("Transient pool exceeds 256 MiB")
    if summary["peak_query_bytes"] > 1024 * 1024:
        failures.append("Timestamp query allocations exceed 1 MiB")
    for column, peak, budget in (("transient_pool_bytes", "peak_transient_pool_bytes", 256 * 1024 * 1024),
                                 ("query_bytes", "peak_query_bytes", 1024 * 1024)):
        measured = max((int(row[column]) for row in samples), default=0)
        if measured > budget:
            failures.append(f"Periodic {column} exceeds its {budget} byte budget")
        if measured > summary[peak]:
            failures.append(f"Summary {peak} is below periodic measurements")
    for column, peak in (("local_current_bytes", "sampled_peak_local_current_bytes"),
                         ("nonlocal_current_bytes", "sampled_peak_nonlocal_current_bytes")):
        if max((int(row[column]) for row in samples), default=0) != summary[peak]:
            failures.append(f"Summary {peak} differs from periodic measurements")
    if any(int(row["private_bytes"]) <= 0 for row in samples):
        failures.append("Invalid periodic process PrivateBytes measurement")
    if len(raw_statistics) != len(samples) * 2:
        failures.append("Expected two View statistics entries for each periodic sample")
    if eligible and (not samples or not raw_statistics):
        failures.append("Long stress has no periodic evidence")
    if any(int(row["failures"]) for row in samples):
        failures.append("Periodic sample records a renderer failure")
    if any(int(row["historySlots"]) > 6 for row in raw_statistics):
        failures.append("History slot count exceeds 2 Views x (inflight 2 + 1)")
    if high_water is not None and high_water["historySlotsHighWater"] > 6:
        failures.append("Measured history slot high-water exceeds 2 Views x (inflight 2 + 1)")
    frames = [int(row["frames"]) for row in samples]
    expected_frames = list(range(128, int(summary["frames"]) + 1, 128))
    if frames != expected_frames:
        failures.append("Periodic frame samples do not match the completed run")
    # Initialize submits one packet before the stress frame counter starts at zero.
    sequence_offset = int(summary["submitted_sequences"]) - int(summary["frames"])
    if sequence_offset != 1:
        failures.append("Stress sequence count must include exactly one initialization packet")
    if [int(row["frame"]) for row in raw_statistics] != [frame for frame in expected_frames for _ in range(2)]:
        failures.append("Periodic statistics are missing, duplicated, or out of frame order")
    identities = set()
    statistics_by_frame = {}
    for row in raw_statistics:
        frame, sequence, view = (int(row[name]) for name in ("frame", "sequence", "view"))
        if row.get("scenario") != "stress":
            failures.append(f"Unexpected statistics scenario at stress frame {frame}")
        # Samples use completed frame counts; the resize command uses the preceding zero-based frame index.
        scale = 1 + (((frame - 1) // 8 + view) % 3)
        expected_extent = (320 * scale, 180 * scale)
        if (int(row["width"]), int(row["height"])) != expected_extent:
            failures.append(f"Stress frame {frame} View {view} extent must match the resize schedule: {expected_extent[0]}x{expected_extent[1]}")
        identity = (frame, sequence, view)
        if identity in identities:
            failures.append(f"Duplicate stress statistics for frame {frame}, sequence {sequence}, View {view}")
        identities.add(identity)
        statistics_by_frame.setdefault(frame, []).append(view)
        if sequence != frame + sequence_offset:
            failures.append(f"Stress statistics sequence does not match frame {frame} and initialization offset")
    for frame in expected_frames:
        if sorted(statistics_by_frame.get(frame, [])) != [0, 1]:
            failures.append(f"Stress sample frame {frame} must contain exactly View 0 and View 1")
    sample_times = [float(row["elapsed_seconds"]) for row in samples]
    if any(not math.isfinite(value) for value in sample_times) or any(b <= a for a, b in zip(sample_times, sample_times[1:])):
        failures.append("Periodic sample timestamps must be finite and strictly increasing")
    final_frame = int(summary["frames"])
    if final_frame <= 0 or final_frame % 128 or summary.get("final_sample_frame") != final_frame or not frames or frames[-1] != final_frame:
        failures.append("Final stress frame is not covered by the final 128-frame sample")
    final_statistics = [row for row in raw_statistics if int(row["frame"]) == final_frame]
    if sorted(int(row["view"]) for row in final_statistics) != [0, 1] or any(
            int(row["sequence"]) != int(summary["submitted_sequences"]) for row in final_statistics):
        failures.append("Final stress sample does not contain both Views at the last submitted sequence")
    if high_water is not None and final_statistics and any(
            max(int(row.get(name, -1)) for row in final_statistics) != high_water[name] for name in HIGH_WATER_FIELDS):
        failures.append("Final sample does not retain the complete observed logical high-water")
    elapsed = float(summary["elapsed_seconds"])
    overshoot = summary.get("overshoot_seconds")
    if elapsed < float(summary["requested_seconds"]) or not isinstance(overshoot, (int, float)) or not math.isfinite(overshoot) or overshoot < 0:
        failures.append("Stress stopped before requested duration or has invalid sampling-cycle overshoot")
    elif not math.isclose(overshoot, elapsed - float(summary["requested_seconds"]), abs_tol=max(.001, elapsed * 1.e-5)):
        failures.append("Stress overshoot does not match completed and requested durations")
    baseline = [int(row["private_bytes"]) for row in samples if elapsed * .25 <= float(row["elapsed_seconds"]) < elapsed * .5]
    tail = [int(row["private_bytes"]) for row in samples if float(row["elapsed_seconds"]) >= elapsed * .75]
    if eligible and (not baseline or not tail):
        failures.append("Long stress is missing second-quarter or final-quarter memory evidence")
    if baseline and tail:
        measured_growth = percentile(tail, .5) - percentile(baseline, .5)
        if eligible and measured_growth > 64 * 1024 * 1024:
            failures.append("Sampled PrivateBytes growth exceeds 64 MiB")
        if not math.isclose(summary["private_median_growth_bytes"], measured_growth, rel_tol=1.e-5, abs_tol=1):
            failures.append("Summary PrivateBytes growth differs from periodic measurements")
    if any(float(row["elapsed_seconds"]) > elapsed or float(row["elapsed_seconds"]) <= 0 for row in samples):
        failures.append("Periodic timestamps lie outside the completed run")
    return {"protocol": 2, "kind": "stress", "long_stress_eligible": eligible,
            "configuration": configuration,
            "summary": summary, "sampled_logical_pool_peaks": peaks, "measured_logical_high_water": high_water,
            "native_validation_audit": native_audit,
            "failures": failures}


def native_xy(directory):
    failures = []
    configuration = read_configuration(directory, failures)
    expected = {"protocol": "native-fixed-extent-conservative-xy-abba-v1", "width": "1920", "height": "1080",
                "warm": "32", "measured_per_segment": "120", "order": "off,on,on,off", "visible_objects": "1",
                "xy_outside_depth_valid_objects": "1024", "validation": "disabled", "timed_statistics": "disabled",
                "timed_readback": "disabled", "transient_budget_bytes": str(512 * 1024 * 1024)}
    if configuration.get("backend") == "dx12":
        expected.update(validation_probe="ID3D12InfoQueue", validation_probe_hresult="-2147467262")
    check_configuration(configuration, expected, failures, "Native XY")
    if configuration.get("backend") not in ("vk_dynamic", "vk_renderpass", "dx12") or not configuration.get("device"):
        failures.append("Native XY is missing the actual backend/device identity")
    if failures:
        return {"kind": "native-xy", "configuration": configuration, "failures": failures}
    width, height = int(configuration["width"]), int(configuration["height"])
    samples = read_csv(directory / "samples.csv", failures)
    summary = read_csv(directory / "summary.csv", failures)
    if len(samples) != 480:
        failures.append("Native XY requires four ABBA segments of 120 measured frames")

    def count(row, name, location):
        value = row.get(name, "")
        if not isinstance(value, str) or not value.isdigit():
            failures.append(f"Invalid native XY integer {name} at {location}")
            return None
        return int(value)

    def number(row, name, location):
        value = row.get(name, "")
        if not isinstance(value, str) or not re.fullmatch(r"[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?", value):
            failures.append(f"Invalid native XY timestamp {name} at {location}")
            return None
        result = float(value)
        if not math.isfinite(result):
            failures.append(f"Nonfinite native XY timestamp {name} at {location}")
            return None
        return result

    order = (0, 1, 1, 0)
    count_names = ("prepared_draws", "opaque_commands", "opaque_instances", "motion_commands", "motion_instances")
    timings = {(f"segment{segment}", metric): [] for segment in range(4) for metric in ("opaque", "motion", "total")}
    frame_ids = {segment: [] for segment in range(4)}
    sequences = []
    transient_peak = query_peak = 0
    for ordinal, row in enumerate(samples):
        location = f"sample row {ordinal}"
        integers = {name: count(row, name, location) for name in
                    ("segment", "conservative_xy", "sample", "sequence", "width", "height", *count_names, "transient_bytes", "query_bytes")}
        if any(value is None for value in integers.values()):
            continue
        segment = integers["segment"]
        if segment not in range(4):
            failures.append(f"Native XY segment is outside ABBA at {location}")
            continue
        if segment != ordinal // 120 or integers["conservative_xy"] != order[segment]:
            failures.append(f"Native XY measured order is not off/on/on/off at {location}")
        if integers["width"] != width or integers["height"] != height:
            failures.append(f"Actual acquired native extent changed at {location}")
        expected_draws = 1025 if order[segment] else 1
        if any(integers[name] != expected_draws for name in count_names):
            failures.append(f"Native XY prepared/opaque/motion command or instance count mismatch at {location}")
        frame_ids[segment].append(integers["sample"])
        sequences.append(integers["sequence"])
        transient_peak = max(transient_peak, integers["transient_bytes"])
        query_peak = max(query_peak, integers["query_bytes"])
        for metric in ("opaque", "motion", "total"):
            value = number(row, f"{metric}_ms", location)
            if value is not None:
                if value <= 0:
                    failures.append(f"Native XY requires positive {metric} GPU timestamps at {location}")
                timings[f"segment{segment}", metric].append(value)
    for segment in range(4):
        if frame_ids[segment] != list(range(120)):
            failures.append(f"Native XY segment{segment} has missing, duplicate or unordered samples")
    if not sequences or min(sequences) <= 0 or any(current <= previous for previous, current in zip(sequences, sequences[1:])):
        failures.append("Native XY completion sequences are not unique and increasing")
    if transient_peak > 512 * 1024 * 1024:
        failures.append("Native XY transient storage exceeds its explicit 512 MiB budget")
    for metric in ("opaque", "motion", "total"):
        timings["off", metric] = timings["segment0", metric] + timings["segment3", metric]
        timings["on", metric] = timings["segment1", metric] + timings["segment2", metric]
    aggregates = {}
    for key, values in timings.items():
        if values:
            aggregates[key] = {"group": key[0], "metric": key[1], "count": len(values),
                               "median_ms": percentile(values, .5), "p95_ms": percentile(values, .95)}
    for metric in ("opaque", "motion", "total"):
        off, on = aggregates.get(("off", metric)), aggregates.get(("on", metric))
        if off and on:
            aggregates["on_minus_off", metric] = {"group": "on_minus_off", "metric": metric, "count": 240,
                                                   "median_ms": on["median_ms"] - off["median_ms"],
                                                   "p95_ms": on["p95_ms"] - off["p95_ms"]}
    summary_keys = []
    for row in summary:
        key = row.get("group"), row.get("metric")
        summary_keys.append(key)
        recomputed = aggregates.get(key)
        if recomputed is None:
            failures.append(f"Unexpected native XY summary group/metric: {key}")
            continue
        recorded_count = count(row, "count", str(key))
        if recorded_count != recomputed["count"]:
            failures.append(f"Native XY summary count differs from raw samples: {key}")
        raw = timings["off", key[1]] + timings["on", key[1]]
        tolerance = max(1.e-6, max(map(abs, raw), default=0) * 2.e-5)
        for metric in ("median_ms", "p95_ms"):
            value = number(row, metric, str(key))
            if value is not None and abs(value - recomputed[metric]) > tolerance:
                failures.append(f"Native XY summary {metric} disagrees with raw GPU samples: {key}")
    expected_keys = {(group, metric) for group in ("segment0", "segment1", "segment2", "segment3", "off", "on", "on_minus_off")
                     for metric in ("opaque", "motion", "total")}
    if len(summary_keys) != 21 or set(summary_keys) != expected_keys:
        failures.append("Native XY requires exactly 21 segment/mode/delta summary rows")
    evidence = []
    reference = None
    for segment in range(4):
        prefix = f"probe_segment{segment}_"
        expected_draws = str(1025 if order[segment] else 1)
        for name, expected_value in {"phase": "0", "acquired_extent": f"{width}x{height}",
                                      **{name: expected_draws for name in count_names}}.items():
            if configuration.get(prefix + name) != expected_value:
                failures.append(f"Native XY probe metadata mismatch: {prefix + name}")
        path = directory / f"segment{segment}-phase0.rgba"
        if not path.is_file():
            failures.append(f"Missing native XY phase-zero evidence: {path}")
            continue
        pixels = path.read_bytes()
        if len(pixels) != width * height * 4:
            failures.append(f"Native XY RGBA evidence has invalid acquired extent/payload: {path}")
            continue
        center = (height // 2 * width + width // 2) * 4
        if pixels[center] <= 100 or pixels[0] != 0:
            failures.append(f"Native XY evidence does not contain the expected visible object and background: {path}")
        equal = reference is None or pixels == reference
        if not equal:
            failures.append(f"Native XY on/off phase-zero evidence differs: {path}")
        if reference is None:
            reference = pixels
        evidence.append({"segment": segment, "phase": 0, "path": path.name, "bytes": len(pixels), "equal_to_segment0": equal,
                         "sha256": hashlib.sha256(pixels).hexdigest(), "center_red": pixels[center], "corner_red": pixels[0]})
    return {"kind": "native-xy", "configuration": configuration, "aggregates": list(aggregates.values()), "evidence": evidence,
            "peak_transient_pool_bytes": transient_peak, "peak_query_bytes": query_peak,
            "measurement_scope": "fixed acquired 1080p native window, ABBA 32 warm/120 measured per segment; GPU timestamps, not throughput",
            "failures": failures}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="One backend's quality, performance, stress, or native-xy directory")
    parser.add_argument("--kind", choices=("quality", "performance", "stress", "native-xy"), required=True)
    parser.add_argument("--require-long", action="store_true")
    args = parser.parse_args()
    if not args.directory.is_dir():
        print(f"Missing capture directory: {args.directory}", file=sys.stderr)
        return 2
    result = stress(args.directory, args.require_long) if args.kind == "stress" else globals()[args.kind.replace("-", "_")](args.directory)
    result["passed"] = not result["failures"]
    destination = args.directory / "analysis.json"
    destination.write_text(json.dumps(result, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    print(f"{args.kind}: {'PASS' if result['passed'] else 'FAIL'}; {destination}")
    for failure in result["failures"]:
        print(f"  {failure}")
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
