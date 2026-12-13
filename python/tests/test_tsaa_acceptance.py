"""Regression tests for the analyzer's evidence validation, using synthetic protocol fixtures."""

import csv
import hashlib
import json
from pathlib import Path
import tempfile
import unittest

import tsaa_acceptance as acceptance


class TsaaAcceptanceEvidenceTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        self.configuration = {
            "protocol": "2", "backend": "dx12", "device": "analyzer test fixture",
            "adapter_identity_source": "ID3D12Device.GetAdapterLuid/native IDXGIAdapter",
            "adapter_luid_high": "0", "adapter_luid_low": "1", "adapter_node_index": "0",
            "logical_high_water_scope": "renderer_lifetime_including_reset_and_failed_candidates",
            "stop_policy": "complete_128_frame_sample_cycle",
            "transient_pool_budget_bytes": str(256 * 1024 * 1024),
            "validation": "enabled", "statistics": "every 128 completed frames", "inflight": "2",
            "submission": "wait for each GPU completion",
            "validation_probe": "d3d12_info_queue1_callback", "validation_error_policy": "fail_on_error_or_corruption",
            "validation_capture_scope": "workload_and_renderer_shutdown", "validation_lifecycle_audit": "external_process_log",
        }

    def write_configuration(self):
        (self.directory / "configuration.txt").write_text(
            "".join(f"{name}={value}\n" for name, value in self.configuration.items()), encoding="utf-8")

    def configure_backend(self, backend):
        self.configuration.update(backend=backend, adapter_node_index="0",
                                  adapter_identity_source="ID3D12Device.GetAdapterLuid/native IDXGIAdapter" if backend == "dx12"
                                  else "VkPhysicalDeviceIDProperties.deviceLUID/EnumAdapterByLuid",
                                  validation_probe="d3d12_info_queue1_callback" if backend == "dx12" else "vulkan_layer_and_process_log",
                                  validation_capture_scope="workload_and_renderer_shutdown" if backend == "dx12" else "external_process_log")

    def write_csv(self, name, rows):
        with (self.directory / name).open("w", newline="", encoding="utf-8") as output:
            writer = csv.DictWriter(output, fieldnames=rows[0])
            writer.writeheader()
            writer.writerows(rows)

    @staticmethod
    def statistic(frame, view, sequence=None, width=1, height=1, scenario="stress"):
        row = {"scenario": scenario, "frame": frame, "sequence": frame + 1 if sequence is None else sequence,
               "view": view, "width": width, "height": height, "weight_sum": 0, "motion_sum": 0,
               "historyBytes": 8, "historySlots": 2, "snapshotBytes": 4, "phase": 0, "resetReason": 0,
               **acceptance.LOGICAL_BUDGETS, "historyBytesHighWater": 8, "historySlotsHighWater": 2,
               "snapshotBytesHighWater": 4}
        row.update({f"reason_{reason}": width * height if reason == 0 else 0 for reason in range(9)})
        return row

    def stress_fixture(self):
        self.summary = {
            "protocol": 2, "requested_seconds": 1800, "elapsed_seconds": 1801, "frames": 512,
            "final_sample_frame": 512, "overshoot_seconds": 1, "failures": 0, "long_stress_eligible": True,
            "private_median_growth_bytes": 0, "peak_transient_pool_bytes": 1024, "peak_query_bytes": 64,
            "stopped": True, "sampled_peak_local_current_bytes": 200, "sampled_peak_nonlocal_current_bytes": 10,
            "completed_sequences": 513, "submitted_sequences": 513,
            "validation_active": True, "validation_errors": 0, "validation_warnings": 0, "validation_capture_failures": 0,
            "validation_filtered_messages_baseline": 0, "validation_filtered_messages": 0, "validation_storage_discarded_messages": 0,
        }
        self.samples = [{"elapsed_seconds": elapsed, "frames": frame, "failures": 0, "private_bytes": 100,
                         "local_current_bytes": 200, "nonlocal_current_bytes": 10,
                         "transient_pool_bytes": 1024, "query_bytes": 64}
                        for frame, elapsed in zip((128, 256, 384, 512), (500, 900, 1400, 1801))]
        resize_samples = ((128, ((320, 180), (640, 360))), (256, ((640, 360), (960, 540))),
                          (384, ((960, 540), (320, 180))), (512, ((320, 180), (640, 360))))
        self.statistics = [self.statistic(frame, view, width=width, height=height)
                           for frame, extents in resize_samples for view, (width, height) in enumerate(extents)]
        parameter = {"vk_dynamic": 0, "vk_renderpass": 1, "dx12": 2}.get(self.configuration.get("backend"), 2)
        if parameter != 2:
            for name in ("validation_errors", "validation_warnings", "validation_capture_failures",
                         "validation_filtered_messages_baseline", "validation_filtered_messages", "validation_storage_discarded_messages"):
                del self.summary[name]
        test_name = f"Windows/TsaaAcceptance.LongStress/{parameter}"
        proof = ("[AuroraDX12] [INFO] : D3D12 debug layer enabled\n" if parameter == 2 else
                 "[AuroraVulkan] [INFO] : enabled instance layer: VK_LAYER_KHRONOS_validation\n"
                 "[AuroraVulkan] [INFO] : debug messenger created\n")
        self.native_log = f"[ RUN      ] {test_name}\n{proof}[       OK ] {test_name} (1802000 ms)\n[  PASSED  ] 1 test.\n"
        self.native_xml = ('<?xml version="1.0" encoding="UTF-8"?>\n'
                           '<testsuites tests="1" failures="0" disabled="0" errors="0" time="1802">\n'
                           '<testsuite name="Windows/TsaaAcceptance" tests="1" failures="0" disabled="0" skipped="0" errors="0" time="1802">\n'
                           f'<testcase name="LongStress/{parameter}" value_param="{parameter}" status="run" result="completed" '
                           'time="1802" classname="Windows/TsaaAcceptance" />\n</testsuite>\n</testsuites>\n')

    def analyze_stress(self):
        self.write_configuration()
        (self.directory / "summary.json").write_text(json.dumps(self.summary), encoding="utf-8")
        self.write_csv("samples.csv", self.samples)
        self.write_csv("statistics.csv", self.statistics)
        for filename, contents in (("native.log", self.native_log), ("native.xml", self.native_xml)):
            path = self.directory / filename
            if contents is None:
                path.unlink(missing_ok=True)
            else:
                path.write_text(contents, encoding="utf-8", newline="")
        return acceptance.stress(self.directory, True)

    def test_valid_long_stress_protocol(self):
        self.stress_fixture()
        self.assertEqual(self.analyze_stress()["failures"], [])

    def test_stress_fixed_configuration_is_required(self):
        original = dict(self.configuration)
        for name in acceptance.STRESS_CONFIGURATION:
            for value in (None, "invalid"):
                with self.subTest(field=name, value=value):
                    self.configuration = dict(original)
                    if value is None:
                        del self.configuration[name]
                    else:
                        self.configuration[name] = value
                    self.stress_fixture()
                    failures = self.analyze_stress()["failures"]
                    self.assertTrue(any(name in error and "Stress protocol" in error for error in failures), failures)

    def test_stress_rejects_invalid_native_identity(self):
        original = dict(self.configuration)
        for name, value in (("backend", "metal"), ("backend", ""), ("device", ""), ("device", "   "),
                            ("adapter_identity_source", "VkPhysicalDeviceIDProperties.deviceLUID/EnumAdapterByLuid"),
                            ("adapter_luid_high", "--1"), ("adapter_luid_high", str(1 << 31)),
                            ("adapter_luid_high", str(-(1 << 31) - 1)), ("adapter_luid_low", "-1"),
                            ("adapter_luid_low", str(1 << 32)), ("adapter_node_index", "32"),
                            ("adapter_node_index", "-1"), ("adapter_node_index", "1"),
                            ("validation_probe", "vulkan_layer_and_process_log"), ("validation_capture_scope", "external_process_log")):
            with self.subTest(field=name, value=value):
                self.configuration = {**original, name: value}
                self.stress_fixture()
                self.assertTrue(self.analyze_stress()["failures"])
        for name in ("backend", "device", "adapter_identity_source", "adapter_luid_high", "adapter_luid_low", "adapter_node_index",
                     "validation_probe", "validation_capture_scope"):
            with self.subTest(missing=name):
                self.configuration = dict(original)
                del self.configuration[name]
                self.stress_fixture()
                self.assertTrue(self.analyze_stress()["failures"])

    def test_stress_accepts_supported_native_identity_boundaries(self):
        for backend in ("dx12", "vk_dynamic", "vk_renderpass"):
            for high in (-(1 << 31), (1 << 31) - 1):
                with self.subTest(backend=backend, luid_high=high):
                    self.configuration.update(backend=backend, adapter_luid_high=str(high), adapter_luid_low=str((1 << 32) - 1),
                                              adapter_node_index="0" if backend == "dx12" else "31",
                                              validation_probe="d3d12_info_queue1_callback" if backend == "dx12" else "vulkan_layer_and_process_log",
                                              validation_capture_scope="workload_and_renderer_shutdown" if backend == "dx12" else "external_process_log",
                                              adapter_identity_source="ID3D12Device.GetAdapterLuid/native IDXGIAdapter" if backend == "dx12"
                                              else "VkPhysicalDeviceIDProperties.deviceLUID/EnumAdapterByLuid")
                    self.stress_fixture()
                    self.assertEqual(self.analyze_stress()["failures"], [])

    def test_stress_requires_actual_validation_evidence(self):
        for field in ("validation_active", "validation_errors", "validation_warnings", "validation_capture_failures"):
            with self.subTest(missing=field):
                self.stress_fixture()
                del self.summary[field]
                self.assertTrue(any(field in failure for failure in self.analyze_stress()["failures"]))
        for field, value in (("validation_active", False), ("validation_active", 1), ("validation_errors", 1),
                             ("validation_capture_failures", 1), ("validation_errors", -1), ("validation_warnings", -1),
                             ("validation_warnings", float("nan")), ("validation_capture_failures", 1 << 64)):
            with self.subTest(field=field, value=value):
                self.stress_fixture()
                self.summary[field] = value
                result = self.analyze_stress()
                self.assertTrue(result["failures"])
                json.dumps(result, allow_nan=False)
        self.stress_fixture()
        self.summary["validation_warnings"] = 7
        self.assertEqual(self.analyze_stress()["failures"], [])

    def test_dx12_storage_diagnostics_do_not_replace_callback_capture(self):
        self.stress_fixture()
        self.summary.update(validation_filtered_messages_baseline=32, validation_filtered_messages=100,
                            validation_storage_discarded_messages=(1 << 64) - 1)
        result = self.analyze_stress()
        self.assertEqual(result["failures"], [])
        self.assertEqual(result["summary"]["validation_storage_discarded_messages"], (1 << 64) - 1)
        for field in ("validation_errors", "validation_capture_failures"):
            with self.subTest(field=field):
                self.summary[field] = 1
                self.assertTrue(any("zero validation" in failure for failure in self.analyze_stress()["failures"]))
                self.summary[field] = 0
        self.configuration["validation_probe"] = "d3d12_info_queue"
        self.assertTrue(any("validation_probe" in failure for failure in self.analyze_stress()["failures"]))

    def test_dx12_storage_diagnostics_require_unsigned_integer_counts(self):
        for field in ("validation_filtered_messages_baseline", "validation_filtered_messages", "validation_storage_discarded_messages"):
            for value in (None, -1, 1 << 64, 1.5, float("nan"), True):
                with self.subTest(field=field, value=value):
                    self.stress_fixture()
                    if value is None:
                        del self.summary[field]
                    else:
                        self.summary[field] = value
                    result = self.analyze_stress()
                    self.assertTrue(any(field in failure for failure in result["failures"]))
                    json.dumps(result, allow_nan=False)

    def test_stress_requires_protocol_two_and_raw_native_files(self):
        self.stress_fixture()
        self.configuration["protocol"] = "1"
        self.summary["protocol"] = 1
        self.assertTrue(any("protocol" in error for error in self.analyze_stress()["failures"]))
        self.configuration["protocol"] = "2"
        for missing in ("native_log", "native_xml"):
            with self.subTest(missing=missing):
                self.stress_fixture()
                setattr(self, missing, None)
                failures = self.analyze_stress()["failures"]
                self.assertTrue(any("Missing raw native evidence" in error for error in failures), failures)

    def test_raw_native_errors_cannot_hide_behind_zero_summary_counts(self):
        for backend in ("vk_dynamic", "vk_renderpass", "dx12"):
            self.configure_backend(backend)
            for message in ("[ERROR] native error", "[FATAL] native fatal", "Vulkan validation ERROR: VUID-test"):
                with self.subTest(backend=backend, message=message):
                    self.stress_fixture()
                    self.native_log += message + "\n"
                    result = self.analyze_stress()
                    self.assertTrue(any("error/fatal diagnostics" in error for error in result["failures"]), result)
                    self.assertEqual(result["native_validation_audit"]["error_count"], 1)

    def test_native_xml_rejects_failed_skipped_wrong_or_forged_case(self):
        for mutation in ("failure", "error", "disabled", "skipped", "notrun", "wrong_backend", "wrong_test",
                         "extra_case", "failure_child", "duplicate_attribute", "truncated", "short_duration"):
            with self.subTest(mutation=mutation):
                self.stress_fixture()
                if mutation in ("failure", "error", "disabled", "skipped"):
                    attribute = {"failure": "failures", "error": "errors"}.get(mutation, mutation)
                    self.native_xml = self.native_xml.replace(f'{attribute}="0"', f'{attribute}="1"', 1)
                elif mutation == "notrun":
                    self.native_xml = self.native_xml.replace('status="run"', 'status="notrun"')
                elif mutation == "wrong_backend":
                    self.native_xml = self.native_xml.replace('LongStress/2', 'LongStress/0').replace('value_param="2"', 'value_param="0"')
                elif mutation == "wrong_test":
                    self.native_xml = self.native_xml.replace('LongStress/', 'Performance/')
                elif mutation == "extra_case":
                    self.native_xml = self.native_xml.replace('</testsuite>', '<testcase name="extra" /></testsuite>')
                elif mutation == "failure_child":
                    self.native_xml = self.native_xml.replace('/>', '><failure message="hidden" /></testcase>', 1)
                elif mutation == "duplicate_attribute":
                    self.native_xml = self.native_xml.replace('tests="1"', 'tests="1" tests="1"', 1)
                elif mutation == "truncated":
                    self.native_xml = self.native_xml.replace('</testsuites>', '')
                else:
                    self.native_xml = self.native_xml.replace('time="1802"', 'time="1"')
                failures = self.analyze_stress()["failures"]
                self.assertTrue(any("Native XML" in error or "Native test duration" in error for error in failures), failures)

    def test_native_log_requires_matching_complete_test_and_validation_proof(self):
        for backend in ("vk_dynamic", "vk_renderpass", "dx12"):
            self.configure_backend(backend)
            for mutation in ("wrong_test", "truncated", "missing_probe", "probe_unavailable"):
                with self.subTest(backend=backend, mutation=mutation):
                    self.stress_fixture()
                    if mutation == "wrong_test":
                        self.native_log = self.native_log.replace('LongStress/', 'Performance/')
                    elif mutation == "truncated":
                        self.native_log = self.native_log.split('[       OK ]')[0]
                    elif mutation == "missing_probe":
                        self.native_log = self.native_log.replace('debug messenger created', 'no probe').replace('D3D12 debug layer enabled', 'no probe')
                    elif backend == "dx12":
                        self.native_log += "[AuroraDX12] [WARN] : failed to enable D3D12 debug layer\n"
                    else:
                        self.native_log += "[AuroraVulkan] [WARN] : validation layer VK_LAYER_KHRONOS_validation is not available; continuing without it\n"
                    self.assertTrue(self.analyze_stress()["failures"])
        self.configure_backend("vk_dynamic")
        for text in ("enabled instance layer: VK_LAYER_KHRONOS_validation", "debug utilities disabled", "failed to setup debug messenger"):
            with self.subTest(vulkan_proof=text):
                self.stress_fixture()
                if text.startswith("enabled"):
                    self.native_log = self.native_log.replace(text, "no layer")
                else:
                    self.native_log += f"[AuroraVulkan] [WARN] : {text}\n"
                self.assertTrue(self.analyze_stress()["failures"])

    def test_raw_native_audit_records_hashes_and_nonfatal_warnings(self):
        for backend in ("vk_dynamic", "dx12"):
            with self.subTest(backend=backend):
                self.configure_backend(backend)
                self.stress_fixture()
                self.native_log += "[Native] [WARN] : nonfatal diagnostic\n"
                self.native_log = self.native_log.replace("\n", "\r\n")
                self.native_xml = "\ufeff" + self.native_xml
                result = self.analyze_stress()
                self.assertEqual(result["failures"], [])
                audit = result["native_validation_audit"]
                self.assertEqual(audit["warning_count"], 1)
                self.assertEqual(audit["error_count"], 0)
                for filename in ("native.log", "native.xml"):
                    content = (self.directory / filename).read_bytes()
                    self.assertEqual(audit["files"][filename], {"bytes": len(content), "sha256": hashlib.sha256(content).hexdigest()})

    def test_stress_rejects_wrong_actual_resize_extent(self):
        for mutation in ("one_pixel", "resize_ignored", "views_swapped", "wrong_scenario"):
            with self.subTest(mutation=mutation):
                self.stress_fixture()
                for row in self.statistics:
                    if mutation == "one_pixel":
                        row.update(width=1, height=1)
                    elif mutation == "resize_ignored":
                        row.update(width=320, height=180)
                    elif mutation == "views_swapped":
                        row["view"] = 1 - row["view"]
                    else:
                        row["scenario"] = "quality"
                    row["reason_0"] = row["width"] * row["height"]
                failures = self.analyze_stress()["failures"]
                self.assertTrue(any("scenario" in error if mutation == "wrong_scenario" else "resize schedule" in error for error in failures), failures)

    def test_periodic_budget_violation_cannot_hide_behind_summary(self):
        for field, limit in (("transient_pool_bytes", 256 * 1024 * 1024), ("query_bytes", 1024 * 1024)):
            with self.subTest(field=field):
                self.stress_fixture()
                self.samples[1][field] = limit + 1
                failures = self.analyze_stress()["failures"]
                self.assertTrue(any(field in error and "budget" in error for error in failures), failures)
                self.assertTrue(any("below periodic" in error for error in failures), failures)

    def test_summary_nonfinite_or_missing_numbers_fail_cleanly(self):
        for field in ("elapsed_seconds", "overshoot_seconds", "private_median_growth_bytes", "peak_query_bytes"):
            for value in (float("nan"), float("inf"), None):
                with self.subTest(field=field, value=value):
                    self.stress_fixture()
                    if value is None:
                        del self.summary[field]
                    else:
                        self.summary[field] = value
                    result = self.analyze_stress()
                    self.assertTrue(any(field in error for error in result["failures"]), result)
                    json.dumps(result, allow_nan=False)

    def test_invalid_periodic_numbers_fail_cleanly(self):
        for field, value in (("elapsed_seconds", "nan"), ("private_bytes", ""), ("transient_pool_bytes", "-1")):
            with self.subTest(field=field):
                self.stress_fixture()
                self.samples[1][field] = value
                failures = self.analyze_stress()["failures"]
                self.assertTrue(any(field in error for error in failures), failures)

    def test_missing_statistics_and_wrong_summary_are_rejected(self):
        for mutation in ("missing_view", "negative_statistics", "missing_field", "growth", "peak", "budget"):
            with self.subTest(mutation=mutation):
                self.stress_fixture()
                if mutation == "missing_view":
                    self.statistics.pop()
                elif mutation == "negative_statistics":
                    self.statistics[0]["historyBytes"] = -1
                elif mutation == "missing_field":
                    self.statistics[1]["reason_0"] = ""
                elif mutation == "growth":
                    self.summary["private_median_growth_bytes"] = 99
                elif mutation == "peak":
                    self.summary["sampled_peak_local_current_bytes"] = 199
                else:
                    self.configuration["transient_pool_budget_bytes"] = "1"
                self.assertTrue(self.analyze_stress()["failures"])

    def performance_fixture(self):
        self.configuration["protocol"] = "1"
        self.configuration["transient_pool_budget_bytes"] = str(512 * 1024 * 1024)
        self.samples, self.statistics, self.memory = [], [], []
        sequence = 0
        for width, height in ((1920, 1080), (2560, 1440), (3840, 2160)):
            for mode in ("none", "tsaa", "none_outline", "tsaa_outline"):
                temporal = mode.startswith("tsaa")
                labels = ["total"]
                if temporal:
                    labels += ["scene.tsaa.motion", "scene.tsaa.resolve", "scene.tsaa.depth", "scene.tsaa.reactive.clear"]
                if mode.endswith("outline"):
                    labels += ["scene.highlight.mask", "scene.highlight.outline"]
                if mode == "tsaa_outline":
                    labels += ["scene.tsaa.overlay.depth"]
                self.samples += [{"width": width, "height": height, "mode": mode, "frame": frame, "pass": label,
                                  "milliseconds": 1, "transient_pool_bytes": 1024, "query_bytes": 64}
                                 for frame in range(120) for label in labels]
                for phase in ("before", "after"):
                    sequence += 1
                    stat = self.statistic(sequence, 0, sequence, width, height, mode)
                    memory = {"width": width, "height": height, "mode": mode, "phase": phase, "sequence": sequence,
                              "local_current_bytes": 200, "nonlocal_current_bytes": 10, "private_bytes": 100}
                    for column, name in zip(("history_bytes", "history_slots", "snapshot_bytes", "history_bytes_high_water",
                                             "history_slots_high_water", "snapshot_bytes_high_water"),
                                            (*acceptance.STAT_FIELDS[:3], *acceptance.HIGH_WATER_FIELDS)):
                        memory[column] = stat[name] if temporal else ""
                    self.memory.append(memory)
                    if temporal:
                        self.statistics.append(stat)

    def analyze_performance(self):
        self.write_configuration()
        self.write_csv("samples.csv", self.samples)
        self.write_csv("memory.csv", self.memory)
        self.write_csv("statistics.csv", self.statistics)
        return acceptance.performance(self.directory)

    def test_performance_budget_nan_and_missing_timing_samples(self):
        self.performance_fixture()
        self.assertEqual(self.analyze_performance()["failures"], [])
        self.configuration["transient_pool_budget_bytes"] = "1"
        self.assertTrue(any("configuration" in error for error in self.analyze_performance()["failures"]))
        self.configuration["transient_pool_budget_bytes"] = str(512 * 1024 * 1024)
        self.samples[0]["milliseconds"] = "nan"
        failures = self.analyze_performance()["failures"]
        self.assertTrue(any("milliseconds" in error for error in failures), failures)
        self.assertTrue(any("120 unique" in error for error in failures), failures)


if __name__ == "__main__":
    unittest.main()
