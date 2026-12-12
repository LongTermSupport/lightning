#!/usr/bin/env python3
"""Contracts for scripts/sample-combined-workload.py (stdlib only)."""
import importlib.util
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
_spec = importlib.util.spec_from_file_location(
    "sample_combined_workload",
    ROOT / "scripts" / "sample-combined-workload.py")
sampler = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sampler)

BUDGETS = {"rss_growth_bytes": 100, "cpu_percent_mean_max": 200.0,
           "cpu_percent_peak_max": 300.0}


def record(samples):
    """samples: {pid: (rss_bytes, cpu_percent_or_None)}"""
    processes = []
    cpu = {}
    for pid, (rss, value) in samples.items():
        unavailable = [] if rss is not None else ["rss_bytes"]
        processes.append({"pid": pid, "cpu_ticks": 0, "rss_bytes": rss,
                          "unavailable": unavailable})
        if value is not None:
            cpu[str(pid)] = value
    return {"type": "sample", "processes": processes, "cpu_percent": cpu}


class CombinedWorkloadSamplerTest(unittest.TestCase):
    def test_missing_counters_are_unavailable_not_zero(self):
        with tempfile.TemporaryDirectory() as tmp:
            proc = Path(tmp) / "4242"
            proc.mkdir()
            sample = sampler.sample_process(4242, proc_root=Path(tmp))
        self.assertIsNone(sample["cpu_ticks"])
        self.assertIsNone(sample["rss_bytes"])
        self.assertEqual(sample["unavailable"], ["cpu_ticks", "rss_bytes"])

    def test_selftest_sees_known_allocation_and_load(self):
        verdict = sampler.run_selftest()
        self.assertTrue(verdict["pass"], verdict)
        self.assertGreaterEqual(verdict["measured_rss_bytes"],
                                sampler.SELFTEST_ALLOC_BYTES // 2)
        self.assertGreater(verdict["cpu_ticks_delta"], 0)

    def test_budget_pass_fail_and_blocked(self):
        ok = sampler.check_samples([record({1: (1000, 10.0)})], BUDGETS,
                                   baseline_rss={1: 1000})
        self.assertEqual(ok["rss_growth_bytes"]["per_pid"]["1"]["status"], "PASS")
        self.assertEqual(ok["_overall"], "PASS")

        over = sampler.check_samples([record({1: (5000, 10.0)})], BUDGETS,
                                     baseline_rss={1: 1000})
        self.assertEqual(over["rss_growth_bytes"]["per_pid"]["1"]["status"], "FAIL")
        self.assertEqual(over["_overall"], "FAIL")

        missing = sampler.check_samples([record({1: (None, None)})], BUDGETS,
                                        baseline_rss={1: 1000})
        self.assertEqual(missing["rss_growth_bytes"]["status"], "BLOCKED")
        self.assertEqual(missing["cpu_percent"]["status"], "BLOCKED")
        self.assertEqual(missing["_overall"], "FAIL")

        hot = sampler.check_samples([record({1: (1000, 500.0)})], BUDGETS,
                                    baseline_rss={1: 1000})
        self.assertEqual(hot["cpu_percent"]["status"], "FAIL")

        incomplete = sampler.check_samples([record({1: (1000, 10.0)})], BUDGETS,
                                           baseline_rss={1: 1000},
                                           phase_complete=False)
        self.assertEqual(incomplete["phase_complete"]["status"], "FAIL")
        self.assertEqual(incomplete["_overall"], "FAIL")

    def test_two_pid_unavailable_and_hot_pid_block_overall(self):
        records = [record({1: (1000, 10.0), 2: (None, None)}),
                   record({1: (1000, 10.0), 2: (None, None)})]
        verdict = sampler.check_samples(
            records, BUDGETS, baseline_rss={1: 1000, 2: 1000})
        self.assertEqual(verdict["rss_growth_bytes"]["per_pid"]["1"]["status"],
                         "PASS")
        self.assertEqual(verdict["rss_growth_bytes"]["per_pid"]["2"]["status"],
                         "BLOCKED")
        self.assertEqual(verdict["rss_growth_bytes"]["status"], "BLOCKED")
        self.assertEqual(verdict["_overall"], "FAIL")

        records = [record({1: (1000, 500.0), 2: (1000, 1.0)})]
        verdict = sampler.check_samples(
            records, BUDGETS, baseline_rss={1: 1000, 2: 1000})
        self.assertEqual(verdict["cpu_percent"]["per_pid"]["1"]["status"], "FAIL")
        self.assertEqual(verdict["cpu_percent"]["per_pid"]["2"]["status"], "PASS")
        self.assertEqual(verdict["_overall"], "FAIL")

    def test_measurement_identity_is_recorded(self):
        identity = sampler.measurement_identity(
            [os.getpid()], "combined", 600, 1)
        self.assertEqual(identity["phase"], "combined")
        self.assertEqual(identity["seconds"], 600)
        self.assertEqual(identity["interval"], 1)
        self.assertTrue(identity["cpu_model"])
        self.assertTrue(identity["uname"]["sysname"])
        self.assertTrue(identity["exe_path"])
        self.assertEqual(len(identity["exe_sha256"]), 64)
        int(identity["exe_sha256"], 16)

    def test_cli_selftest_exit_code(self):
        done = subprocess.run(
            [sys.executable, "-B",
             str(ROOT / "scripts" / "sample-combined-workload.py"),
             "--selftest"],
            capture_output=True, text=True, timeout=60)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertTrue(json.loads(done.stdout)["pass"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
