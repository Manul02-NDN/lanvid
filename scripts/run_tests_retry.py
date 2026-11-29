#!/usr/bin/env python3
"""Runs a lanvid/crosslink test binary; re-runs each failed test ONCE on its own.

Real-time tests (UDP loopback, jitter buffers, 48 kHz pacing) occasionally miss a
deadline on shared CI VMs when the scheduler starves a thread for tens of ms.
A genuine regression fails again in isolation; a scheduler hiccup does not.

usage: run_tests_retry.py <test-binary> [extra args...]
"""
import re
import subprocess
import sys


def run(cmd):
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    sys.stdout.write(proc.stdout)
    sys.stdout.flush()
    return proc.returncode, proc.stdout


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    cmd = sys.argv[1:]
    code, out = run(cmd)
    if code == 0:
        return 0
    failed = sorted(set(re.findall(r"^\[FAIL\] (\S+)\s*$", out, flags=re.M)))
    if not failed:
        print(f"::error::{cmd[0]} exited with {code} without naming a failed test (crash?)")
        return code or 1
    print(f"\n=== Retrying {len(failed)} failed test(s) once in isolation: {', '.join(failed)}")
    still = []
    for name in failed:
        rc, _ = run(cmd + [name])
        if rc != 0:
            still.append(name)
    if still:
        print(f"::error::Failed again on retry: {', '.join(still)}")
        return 1
    print(f"::warning::Flaky on first run, passed on retry: {', '.join(failed)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
