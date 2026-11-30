#!/usr/bin/env python3
"""Rebuild the pinned Bergamot source on this runner and compare the output.

The locked nixpkgs derivation vendors Bergamot at the recorded revision. Nix
`--rebuild` compiles that derivation from source instead of accepting the
binary-cache copy, then checks the result byte-for-byte against its store path.
"""

import json
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROVENANCE = json.loads((HERE / "model-provenance.json").read_text())["engine"]


def report(message):
    print(f"BERGAMOT-SOURCE-BUILD: {message}", flush=True)


def fail(message):
    report(f"FAIL: {message}")
    return 1


def main():
    derivation = os.environ.get("LIGHTNING_BERGAMOT_DRV")
    if not derivation:
        return fail("LIGHTNING_BERGAMOT_DRV is unset: the locked dev shell has no pinned Bergamot source build")
    if not Path(derivation).is_file():
        return fail(f"pinned Bergamot derivation is missing: {derivation}")
    if "translatelocally" not in derivation:
        return fail(f"unexpected derivation for the Bergamot lane: {derivation}")

    report(f"rebuilding translateLocally {PROVENANCE['translate_locally_revision'][:12]} "
           f"(Bergamot {PROVENANCE['bergamot_revision'][:12]}, BUILD_ARCH={PROVENANCE['build_arch']})")
    command = [
        "nix", "--extra-experimental-features", "nix-command flakes",
        "build", "--rebuild", "--no-link", "--print-out-paths", derivation,
    ]
    try:
        rebuilt = subprocess.run(command, text=True, capture_output=True, timeout=2100)
    except subprocess.TimeoutExpired:
        return fail("source rebuild did not finish in 35 minutes")
    if rebuilt.stdout.strip():
        report(f"output: {rebuilt.stdout.strip()}")
    if rebuilt.returncode != 0:
        detail = (rebuilt.stderr or rebuilt.stdout).strip()
        return fail(f"source rebuild failed ({rebuilt.returncode}): {detail[-4000:]}")
    report("PASS: pinned source compiled and linked, output matched the locked store path")
    return 0


if __name__ == "__main__":
    sys.exit(main())
