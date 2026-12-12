#!/usr/bin/env python3
"""Sample Lightning processes through idle/single/combined/cooldown phases.

Output is JSONL with per-process CPU ticks, RSS and an ``unavailable`` list;
a missing counter is recorded as null, never as zero. ``--check`` compares a
recorded run against the pre-declared budgets below, which no CLI option can
relax. ``--selftest`` validates the sampler against a child process with a
known allocation and CPU load before any measurement is trusted.
"""
import argparse
import datetime
import hashlib
import json
import os
import statistics
import subprocess
import sys
import time
from pathlib import Path

# Pre-declared before a run; a result outside them is reported, not re-budgeted.
BUDGETS = {
    "rss_growth_bytes": 512 * 1024 * 1024,
    "cpu_percent_mean_max": 200.0,
    "cpu_percent_peak_max": 300.0,
}

SELFTEST_ALLOC_BYTES = 32 * 1024 * 1024


def ticks_per_second():
    return os.sysconf("SC_CLK_TCK")


def page_size():
    return os.sysconf("SC_PAGE_SIZE")


def read_stat(proc):
    text = proc.joinpath("stat").read_text()
    fields = text.rsplit(")", 1)[1].split()
    # utime/stime are fields 14/15 overall (indices 11/12 after comm), starttime 22.
    return int(fields[11]) + int(fields[12]), int(fields[19])


def read_rss_bytes(proc):
    for line in proc.joinpath("status").read_text().splitlines():
        if line.startswith("VmRSS:"):
            return int(line.split()[1]) * 1024
    return int(proc.joinpath("statm").read_text().split()[1]) * page_size()


def sample_process(pid, proc_root=Path("/proc")):
    proc = proc_root / str(pid)
    sample = {"pid": pid, "cpu_ticks": None, "rss_bytes": None,
              "unavailable": []}
    try:
        ticks, _started = read_stat(proc)
        sample["cpu_ticks"] = ticks
    except (FileNotFoundError, ProcessLookupError, PermissionError, OSError,
            ValueError, IndexError):
        sample["unavailable"].append("cpu_ticks")
    try:
        sample["rss_bytes"] = read_rss_bytes(proc)
    except (FileNotFoundError, ProcessLookupError, PermissionError, OSError,
            ValueError, IndexError):
        sample["unavailable"].append("rss_bytes")
    return sample


def cpu_percent(previous_ticks, current_ticks, elapsed):
    if previous_ticks is None or current_ticks is None or elapsed <= 0:
        return None
    return (current_ticks - previous_ticks) / elapsed / ticks_per_second() * 100.0


def _combine(statuses):
    if any(s == "FAIL" for s in statuses):
        return "FAIL"
    if any(s != "PASS" for s in statuses):
        return "BLOCKED"
    return "PASS"


def check_samples(records, budgets=BUDGETS, baseline_rss=None,
                  phase_complete=True):
    """Per-PID verdicts; any unavailable counter blocks that PID's metric."""
    baseline = {}
    if isinstance(baseline_rss, dict):
        baseline = {str(k): v for k, v in baseline_rss.items()}
    elif baseline_rss is not None:
        baseline = {"*": baseline_rss}
    pids = []
    for record in records:
        for process in record["processes"]:
            if process["pid"] not in pids:
                pids.append(process["pid"])
    rss_per_pid = {}
    cpu_per_pid = {}
    for pid in pids:
        key = str(pid)
        rss_values = []
        cpu_values = []
        unavailable = False
        seen = False
        for record in records:
            for process in record["processes"]:
                if process["pid"] != pid:
                    continue
                seen = True
                if process["rss_bytes"] is None or process["unavailable"]:
                    unavailable = True
                else:
                    rss_values.append(process["rss_bytes"])
            value = record["cpu_percent"].get(key)
            if value is None:
                unavailable = True
            else:
                cpu_values.append(value)
        base = baseline.get(key, baseline.get("*"))
        if unavailable or not rss_values:
            rss_per_pid[key] = {"status": "BLOCKED", "measured": None,
                                "budget": budgets["rss_growth_bytes"]}
        elif base is None:
            rss_per_pid[key] = {"status": "BLOCKED", "measured": None,
                                "budget": budgets["rss_growth_bytes"],
                                "reason": "no idle baseline for this PID"}
        else:
            growth = max(rss_values) - base
            rss_per_pid[key] = {
                "status": "PASS" if growth <= budgets["rss_growth_bytes"] else "FAIL",
                "measured": growth, "budget": budgets["rss_growth_bytes"]}
        if unavailable or not cpu_values:
            cpu_per_pid[key] = {"status": "BLOCKED", "measured": None,
                                "budget": {"mean_max": budgets["cpu_percent_mean_max"],
                                           "peak_max": budgets["cpu_percent_peak_max"]}}
        else:
            mean_cpu = statistics.fmean(cpu_values)
            peak_cpu = max(cpu_values)
            cpu_per_pid[key] = {
                "status": ("PASS" if mean_cpu <= budgets["cpu_percent_mean_max"]
                           and peak_cpu <= budgets["cpu_percent_peak_max"] else "FAIL"),
                "measured": {"mean": mean_cpu, "peak": peak_cpu},
                "budget": {"mean_max": budgets["cpu_percent_mean_max"],
                           "peak_max": budgets["cpu_percent_peak_max"]}}
    results = {
        "rss_growth_bytes": {"status": _combine([v["status"] for v in rss_per_pid.values()]),
                             "per_pid": rss_per_pid,
                             "budget": budgets["rss_growth_bytes"]},
        "cpu_percent": {"status": _combine([v["status"] for v in cpu_per_pid.values()]),
                        "per_pid": cpu_per_pid,
                        "budget": {"mean_max": budgets["cpu_percent_mean_max"],
                                   "peak_max": budgets["cpu_percent_peak_max"]}},
        "phase_complete": {"status": "PASS" if phase_complete else "FAIL",
                           "measured": phase_complete},
    }
    results["_overall"] = ("PASS" if all(v["status"] == "PASS"
                                         for v in results.values()) else "FAIL")
    return results


def measurement_identity(pids, phase, seconds, interval):
    """Hardware/binary identity recorded before any phase measurement."""
    cpu_model = None
    try:
        for line in Path("/proc/cpuinfo").read_text().splitlines():
            if line.startswith("model name"):
                cpu_model = line.split(":", 1)[1].strip()
                break
    except OSError:
        pass
    exe_path = None
    exe_sha256 = None
    if pids:
        try:
            exe_path = str(Path("/proc") / str(pids[0]) / "exe")
            exe_path = os.readlink(exe_path)
            digest = hashlib.sha256()
            with open(exe_path, "rb") as handle:
                for chunk in iter(lambda: handle.read(1024 * 1024), b""):
                    digest.update(chunk)
            exe_sha256 = digest.hexdigest()
        except OSError:
            exe_path = None
            exe_sha256 = None
    return {"phase": phase, "seconds": seconds, "interval": interval,
            "cpu_model": cpu_model or os.uname().machine,
            "uname": {"sysname": os.uname().sysname,
                      "nodename": os.uname().nodename,
                      "release": os.uname().release,
                      "version": os.uname().version,
                      "machine": os.uname().machine},
            "exe_path": exe_path, "exe_sha256": exe_sha256,
            "pids": list(pids)}


def run_selftest():
    child_code = (
        "import time\n"
        f"buf = bytearray({SELFTEST_ALLOC_BYTES})\n"
        "for i in range(0, len(buf), 4096):\n"
        "    buf[i] = 1\n"
        "end = time.monotonic() + 1.0\n"
        "while time.monotonic() < end:\n"
        "    pass\n"
        "time.sleep(30)\n")
    child = subprocess.Popen([sys.executable, "-c", child_code])
    try:
        time.sleep(0.3)
        first = sample_process(child.pid)
        time.sleep(0.5)
        second = sample_process(child.pid)
        rss = second["rss_bytes"]
        ticks_delta = None
        if first["cpu_ticks"] is not None and second["cpu_ticks"] is not None:
            ticks_delta = second["cpu_ticks"] - first["cpu_ticks"]
        verdict = {
            "type": "selftest",
            "alloc_bytes": SELFTEST_ALLOC_BYTES,
            "measured_rss_bytes": rss,
            "cpu_ticks_delta": ticks_delta,
            "unavailable": second["unavailable"],
            "pass": bool(rss is not None and rss >= SELFTEST_ALLOC_BYTES // 2
                         and ticks_delta is not None and ticks_delta > 0
                         and not second["unavailable"]),
        }
        return verdict
    finally:
        child.terminate()
        child.wait(timeout=5)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pid", type=int, action="append", required=True,
                        dest="pids", help="repeatable; process to sample")
    parser.add_argument("--phase", required=True,
                        choices=("idle", "single", "combined", "cooldown"))
    parser.add_argument("--seconds", type=float, default=120)
    parser.add_argument("--interval", type=float, default=1)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--baseline-rss", action="append", default=None,
                        metavar="PID:BYTES",
                        help="idle median RSS per PID for checks; repeatable")
    parser.add_argument("--check-only", action="store_true",
                        help="only evaluate an existing JSONL run")
    args = parser.parse_args()

    if args.check_only:
        records = [json.loads(line) for line in args.output.read_text().splitlines()
                   if line.strip()]
        samples = [r for r in records if r.get("type") == "sample"]
        summaries = [r for r in records if r.get("type") == "summary"]
        phase_complete = all(s.get("complete", False) for s in summaries) \
            if summaries else False
        baseline = {}
        for item in args.baseline_rss or []:
            pid_text, _, bytes_text = item.partition(":")
            baseline[pid_text] = int(bytes_text)
        verdict = check_samples(samples, baseline_rss=baseline,
                                phase_complete=phase_complete)
        print(json.dumps(verdict, indent=2))
        return 0 if verdict["_overall"] == "PASS" else 1

    if args.seconds <= 0 or args.interval <= 0:
        parser.error("seconds and interval must be positive")
    identities = {}
    for pid in args.pids:
        proc = Path("/proc") / str(pid)
        try:
            exe = Path(os.readlink(proc / "exe")).name
            identities[pid] = read_stat(proc)[1]
        except (FileNotFoundError, ProcessLookupError, OSError,
                ValueError, IndexError):
            parser.error(f"PID {pid} is not readable in /proc")
        if exe != "lightning-matrix":
            parser.error(f"PID {pid} is not the lightning-matrix executable: {exe}")

    fd = os.open(args.output, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    complete = True
    with os.fdopen(fd, "w") as output:
        hardware = {"cpus": os.cpu_count(),
                    "mem_total_bytes": None}
        for line in Path("/proc/meminfo").read_text().splitlines():
            if line.startswith("MemTotal:"):
                hardware["mem_total_bytes"] = int(line.split()[1]) * 1024
        start_record = {"type": "start",
                        "start_ticks": identities, "hardware": hardware,
                        "budgets": BUDGETS}
        start_record.update(measurement_identity(
            args.pids, args.phase, args.seconds, args.interval))
        output.write(json.dumps(start_record) + "\n")
        previous = {pid: sample_process(pid) for pid in args.pids}
        begin = last = time.monotonic()
        while last - begin < args.seconds:
            time.sleep(min(args.interval, args.seconds - (last - begin)))
            now = time.monotonic()
            elapsed = now - last
            processes = []
            cpu = {}
            dead = False
            for pid in args.pids:
                try:
                    started = read_stat(Path("/proc") / str(pid))[1]
                except (FileNotFoundError, ProcessLookupError, OSError,
                        ValueError, IndexError):
                    started = None
                if started != identities[pid]:
                    complete = False
                    dead = True
                    break
                current = sample_process(pid)
                processes.append(current)
                value = cpu_percent(previous[pid]["cpu_ticks"],
                                    current["cpu_ticks"], elapsed)
                if value is not None:
                    cpu[str(pid)] = value
                previous[pid] = current
            if dead:
                break
            if not cpu or any(p["unavailable"] for p in processes):
                complete = False
            output.write(json.dumps({
                "type": "sample",
                "utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
                "elapsed": now - begin, "interval": elapsed,
                "processes": processes, "cpu_percent": cpu}) + "\n")
            output.flush()
            last = now
        output.write(json.dumps({"type": "summary", "phase": args.phase,
                                 "seconds": last - begin,
                                 "complete": complete}) + "\n")
        print(json.dumps({"phase": args.phase, "seconds": last - begin,
                          "complete": complete}))
    return 0 if complete else 1


if __name__ == "__main__":
    if "--selftest" in sys.argv:
        verdict = run_selftest()
        print(json.dumps(verdict))
        sys.exit(0 if verdict["pass"] else 1)
    sys.exit(main())
