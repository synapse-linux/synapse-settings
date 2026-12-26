#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""End-to-end tests for S2-S4 C11 desktop preferences (Input, 64-Locale, Time, DND, Defaults, About)."""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest

SETTINGS_BIN = Path("build/synapse-settings-test")
ACK = "synapse-settings/desktop/v1"


class DesktopSettingsTests(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="synapse-desk-")
        self.addCleanup(tmp.cleanup)
        self.state_dir = Path(tmp.name) / "state"

    def run_cli(self, *args: str) -> subprocess.CompletedProcess[str]:
        env = dict(os.environ)
        env["LC_ALL"] = "C"
        env["SYNAPSE_SETTINGS_DESKTOP_STATE_DIR"] = str(self.state_dir)
        return subprocess.run(
            [str(SETTINGS_BIN), "desktop", *args],
            env=env, capture_output=True, text=True, timeout=15,
        )

    def test_status_plan_apply_and_0600_storage(self) -> None:
        st = self.run_cli("status", "--format", "json")
        self.assertEqual(st.returncode, 0, st.stderr)
        doc = json.loads(st.stdout)
        self.assertEqual(doc["schema"], "synapse.settings.desktop/v1")
        self.assertEqual(doc["localeTime"]["pinnedLocaleCount"], 64)
        self.assertEqual(doc["localeTime"]["locale"], "en_US")
        self.assertFalse(doc["workflow"]["doNotDisturb"])

        # Plan locale switch to pinned it_IT
        pl = self.run_cli("plan", "--key", "locale", "--value", "it_IT", "--format", "json")
        self.assertEqual(pl.returncode, 0, pl.stderr)
        pdoc = json.loads(pl.stdout)
        sha = pdoc["plan"]["planSha256"]
        self.assertEqual(len(sha), 64)

        # Reject missing ack and wrong sha
        self.assertEqual(self.run_cli("apply", "--key", "locale", "--value", "it_IT", "--confirm", sha).returncode, 2)
        self.assertEqual(self.run_cli("apply", "--key", "locale", "--value", "it_IT", "--confirm", "0" * 64, "--ack", ACK).returncode, 2)

        # Apply succeeds and persists with mode 0600
        ap = self.run_cli("apply", "--key", "locale", "--value", "it_IT", "--confirm", sha, "--ack", ACK, "--format", "json")
        self.assertEqual(ap.returncode, 0, ap.stderr)
        adoc = json.loads(ap.stdout)
        self.assertEqual(adoc["status"], "applied")
        self.assertEqual(adoc["localeTime"]["locale"], "it_IT")
        self.assertEqual(stat.S_IMODE((self.state_dir / "desktop-prefs.json").stat().st_mode), 0o600)

        # Toggle DND and verify persistence
        p_dnd = json.loads(self.run_cli("plan", "--key", "notifications.dnd", "--value", "true", "--format", "json").stdout)
        a_dnd = json.loads(self.run_cli(
            "apply", "--key", "notifications.dnd", "--value", "true",
            "--confirm", p_dnd["plan"]["planSha256"], "--ack", ACK, "--format", "json",
        ).stdout)
        self.assertTrue(a_dnd["workflow"]["doNotDisturb"])

    def test_rejects_unpinned_locale_and_invalid_values(self) -> None:
        bad = [
            ("locale", "zz_FAKE"),
            ("keyboard.repeatDelayMs", "50"),
            ("timezone", "../etc/passwd"),
            ("defaults.browser", "/bin/sh"),
            ("notifications.dnd", "maybe"),
            ("unknown.key", "true"),
        ]
        for k, v in bad:
            with self.subTest(key=k, value=v):
                self.assertEqual(self.run_cli("plan", "--key", k, "--value", v, "--format", "json").returncode, 2)


if __name__ == "__main__":
    p = argparse.ArgumentParser(add_help=False)
    p.add_argument("--settings-bin", type=Path)
    ns, rest = p.parse_known_args()
    if ns.settings_bin:
        SETTINGS_BIN = ns.settings_bin
    sys.argv = [sys.argv[0], *rest]
    unittest.main()
