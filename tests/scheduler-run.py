#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""End-to-end tests for synapse-settings scheduler mediation over synapse-scheduler."""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SETTINGS_BIN = Path("build/synapse-settings-test")
SCHEDULER_BIN = Path("../synapse-os-kernel-scheduler-layers/.work/scheduler-build/synapse-scheduler-test")


class SettingsSchedulerTests(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="synapse-settings-sched-")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.sysfs = self.root / "sysfs"
        self.bindir = self.root / "bin"
        self.bindir.mkdir()
        self.lock_path = self.root / "composition.lock.json"
        self.scxctl = self.bindir / "scxctl"

    def make_sysfs(self, state: str = "disabled", ops: str | None = None) -> None:
        self.sysfs.mkdir(exist_ok=True)
        (self.sysfs / "state").write_text(state + "\n", encoding="utf-8")
        rdir = self.sysfs / "root"
        rdir.mkdir(exist_ok=True)
        if ops is not None:
            (rdir / "ops").write_text(ops + "\n", encoding="utf-8")
        elif (rdir / "ops").exists():
            (rdir / "ops").unlink()

    def install_fake_scxctl(self) -> None:
        script = f"""#!/bin/sh
set -eu
SYSFS="{self.sysfs}"
case "${{1:-}}" in
  stop) printf 'disabled\\n' > "$SYSFS/state"; rm -f "$SYSFS/root/ops" ;;
  start|switch)
    sched=""
    shift
    while [ "$#" -gt 0 ]; do
      if [ "$1" = "--sched" ]; then sched="$2"; shift 2; else shift; fi
    done
    printf 'enabled\\n' > "$SYSFS/state"
    mkdir -p "$SYSFS/root"
    printf '%s_1.0\\n' "${{sched#scx_}}" > "$SYSFS/root/ops"
    ;;
  *) exit 2 ;;
esac
"""
        self.scxctl.write_text(script, encoding="utf-8")
        self.scxctl.chmod(0o755)
        for name in ("scx_lavd", "scx_bpfland"):
            p = self.bindir / name
            p.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
            p.chmod(0o755)
        self.lock_path.write_text(
            json.dumps({"schema": 1, "kernel": {"layer_id": "kernel.cachyos.bore", "variant": "cachyos-bore"}}),
            encoding="utf-8",
        )

    def run_settings(self, *args: str, scheduler_bin: Path | None = None) -> subprocess.CompletedProcess[str]:
        env = dict(os.environ)
        env.update({
            "LC_ALL": "C",
            "SYNAPSE_SETTINGS_TEST_SCHEDULER_BIN": str(scheduler_bin or SCHEDULER_BIN),
            "SYNAPSE_SCHED_TEST_SYSFS": str(self.sysfs),
            "SYNAPSE_SCHED_TEST_SCXCTL": str(self.scxctl),
            "SYNAPSE_SCHED_TEST_BINDIR": str(self.bindir),
            "SYNAPSE_SCHED_TEST_LOCK": str(self.lock_path),
        })
        return subprocess.run([str(SETTINGS_BIN), *args], env=env, capture_output=True, text=True, timeout=15)

    def test_end_to_end_status_plan_apply_and_ack_gate(self) -> None:
        self.make_sysfs(state="disabled")
        self.install_fake_scxctl()

        st = self.run_settings("scheduler", "status", "--format", "json")
        self.assertEqual(st.returncode, 0, st.stderr)
        st_doc = json.loads(st.stdout)
        self.assertEqual(st_doc["schema"], "synapse.scheduler.scx/v1")
        self.assertEqual(st_doc["kernel"]["layerId"], "kernel.cachyos.bore")
        self.assertTrue(st_doc["schedExt"]["supported"])

        pl = self.run_settings("scheduler", "plan", "--preset", "local-ai-unified", "--format", "json")
        self.assertEqual(pl.returncode, 0, pl.stderr)
        pl_doc = json.loads(pl.stdout)
        self.assertEqual(pl_doc["status"], "planned")
        sha = pl_doc["plan"]["planSha256"]

        # Missing --ack must be rejected before invoking backend
        no_ack = self.run_settings("scheduler", "apply", "--preset", "local-ai-unified",
                                   "--confirm", sha, "--format", "json")
        self.assertEqual(no_ack.returncode, 2)
        self.assertEqual(json.loads(no_ack.stdout)["status"], "rejected")

        # Valid apply with exact --ack and --confirm succeeds and updates sysfs
        ok = self.run_settings("scheduler", "apply", "--preset", "local-ai-unified",
                               "--confirm", sha, "--ack", "synapse-settings/scheduler-scx/v1",
                               "--format", "json")
        self.assertEqual(ok.returncode, 0, ok.stderr)
        ok_doc = json.loads(ok.stdout)
        self.assertEqual(ok_doc["status"], "applied")
        self.assertEqual(ok_doc["schedExt"]["ops"], "bpfland_1.0")

    def test_missing_or_malformed_backend_fails_closed(self) -> None:
        missing = self.run_settings("scheduler", "status", "--format", "json",
                                    scheduler_bin=self.root / "nonexistent-scheduler")
        self.assertEqual(missing.returncode, 0)
        self.assertEqual(json.loads(missing.stdout)["status"], "unavailable")

        bad_bin = self.root / "bad-scheduler"
        bad_bin.write_text("#!/bin/sh\nprintf 'not-json'\n", encoding="utf-8")
        bad_bin.chmod(0o755)
        bad = self.run_settings("scheduler", "status", "--format", "json", scheduler_bin=bad_bin)
        self.assertEqual(bad.returncode, 1)
        self.assertEqual(json.loads(bad.stdout)["status"], "rejected")


if __name__ == "__main__":
    p = argparse.ArgumentParser(add_help=False)
    p.add_argument("--settings-bin", type=Path)
    p.add_argument("--scheduler-bin", type=Path)
    ns, rest = p.parse_known_args()
    if ns.settings_bin:
        SETTINGS_BIN = ns.settings_bin
    if ns.scheduler_bin:
        SCHEDULER_BIN = ns.scheduler_bin
    sys.argv = [sys.argv[0], *rest]
    unittest.main()
