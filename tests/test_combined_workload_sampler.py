#!/usr/bin/env python3
"""Contracts for scripts/sample-combined-workload.py (stdlib only)."""
import importlib.util
import json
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


def record(rss, cpu=None):
    return {"type": "sample",
            "processes": [{"pid": 1, "cpu_ticks": 0, "rss_bytes": rss,
                           "unavailable": []}],
            "cpu_percent": {"1": cpu} if cpu is not None else {}}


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
        budgets = {"rss_growth_bytes": 100, "cpu_percent_mean_max": 200.0,
                   "cpu_percent_peak_max": 300.0}
        ok = sampler.check_samples([record(1000, 10.0)], budgets,
                                   baseline_rss=1000)
        self.assertEqual(ok["rss_growth_bytes"]["status"], "PASS")
        self.assertEqual(ok["_overall"], "PASS")

        over = sampler.check_samples([record(5000, 10.0)], budgets,
                                     baseline_rss=1000)
        self.assertEqual(over["rss_growth_bytes"]["status"], "FAIL")
        self.assertEqual(over["_overall"], "FAIL")

        missing = sampler.check_samples([record(None)], budgets,
                                        baseline_rss=1000)
        self.assertEqual(missing["rss_growth_bytes"]["status"], "BLOCKED")
        self.assertEqual(missing["cpu_percent"]["status"], "BLOCKED")
        self.assertEqual(missing["_overall"], "FAIL")

        hot = sampler.check_samples([record(1000, 500.0)], budgets,
                                    baseline_rss=1000)
        self.assertEqual(hot["cpu_percent"]["status"], "FAIL")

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
