#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline E2E test suite for Phase 2 synapse-session-net-helper (fwmark policy routing + nftables kill-switch)."""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

HELPER_BIN = Path("build/synapse-session-net-helper-test")
ACK = "synapse-settings/session-net-kernel/v1"


class SessionNetKernelHelperTests(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="synapse-khelper-")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.bin_dir = self.root / "bins"
        self.bin_dir.mkdir()
        self.ip_log = self.root / "ip.log"
        self.nft_log = self.root / "nft.log"
        self.nft_stdin = self.root / "nft.stdin"

        ip_stub = self.bin_dir / "ip"
        ip_stub.write_text(
            f"#!/bin/sh\nprintf 'ip' >> '{self.ip_log}'\n"
            f"for a in \"$@\"; do printf ' %s' \"$a\" >> '{self.ip_log}'; done\n"
            f"printf '\\n' >> '{self.ip_log}'\nexit 0\n",
            encoding="utf-8",
        )
        ip_stub.chmod(0o755)

        nft_stub = self.bin_dir / "nft"
        nft_stub.write_text(
            f"#!/bin/sh\nprintf 'nft' >> '{self.nft_log}'\n"
            f"for a in \"$@\"; do printf ' %s' \"$a\" >> '{self.nft_log}'; done\n"
            f"printf '\\n' >> '{self.nft_log}'\n"
            f"cat >> '{self.nft_stdin}'\nexit 0\n",
            encoding="utf-8",
        )
        nft_stub.chmod(0o755)

    def run_helper(self, *args: str, cap_net_admin: bool = True) -> subprocess.CompletedProcess[str]:
        env = dict(os.environ)
        env["LC_ALL"] = "C"
        env["SYNAPSE_SETTINGS_TEST_KERNEL_BIN_DIR"] = str(self.bin_dir)
        env["SYNAPSE_SETTINGS_TEST_CAP_NET_ADMIN"] = "1" if cap_net_admin else "0"
        return subprocess.run([str(HELPER_BIN), *args], env=env, capture_output=True, text=True, timeout=15)

    def test_vpn_plan_apply_and_teardown_never_touch_main_table(self) -> None:
        common = [
            "--profile", "corp-vpn", "--kind", "vpn",
            "--cgroup", "user.slice/synapse-shell-work.scope",
            "--interface", "wg0", "--format", "json",
        ]
        pl = self.run_helper("plan", *common)
        self.assertEqual(pl.returncode, 0, pl.stderr)
        pdoc = json.loads(pl.stdout)
        self.assertEqual(pdoc["schema"], "synapse.settings.session-net-kernel/v1")
        self.assertFalse(pdoc["touchesGlobalMainTable"])
        self.assertGreaterEqual(pdoc["tableId"], 52000)
        self.assertLessEqual(pdoc["tableId"], 52999)
        self.assertTrue(pdoc["fwmark"].startswith("0x53"))
        self.assertIn("oifname != \"wg0\" drop", pdoc["nftRuleset"])
        plan_sha = pdoc["planSha256"]

        # Dry-run executes nothing
        dr = self.run_helper("apply", *common, "--dry-run")
        self.assertEqual(dr.returncode, 0, dr.stderr)
        self.assertEqual(json.loads(dr.stdout)["status"], "dry-run")
        self.assertFalse(self.ip_log.exists())
        self.assertFalse(self.nft_log.exists())

        # Fail-closed without ack, with wrong planSha256, or without CAP_NET_ADMIN
        self.assertEqual(self.run_helper("apply", *common, "--confirm", plan_sha).returncode, 2)
        self.assertEqual(self.run_helper("apply", *common, "--confirm", "0" * 64, "--ack", ACK).returncode, 2)
        no_cap = self.run_helper("apply", *common, "--confirm", plan_sha, "--ack", ACK, cap_net_admin=False)
        self.assertEqual(no_cap.returncode, 4)
        self.assertEqual(json.loads(no_cap.stdout)["reason"], "cap-net-admin-required")

        # Real apply executes allowlisted ip + nft via fork+execv
        ap = self.run_helper("apply", *common, "--confirm", plan_sha, "--ack", ACK)
        self.assertEqual(ap.returncode, 0, ap.stdout + ap.stderr)
        self.assertEqual(json.loads(ap.stdout)["status"], "applied")

        ip_lines = self.ip_log.read_text(encoding="utf-8").splitlines()
        tbl = str(pdoc["tableId"])
        self.assertIn(f"ip route replace default dev wg0 table {tbl}", ip_lines)
        self.assertTrue(any(f"ip rule add fwmark {pdoc['fwmark']} lookup {tbl}" in l for l in ip_lines))
        self.assertTrue(any(f"ip rule add fwmark {pdoc['fwmark']} blackhole" in l for l in ip_lines))
        self.assertFalse(any("table main" in l or "table 254" in l for l in ip_lines))
        self.assertIn("socket cgroupv2 level 2 \"user.slice/synapse-shell-work.scope\"",
                      self.nft_stdin.read_text(encoding="utf-8"))

        # Teardown requires its own planSha256 (cannot replay apply token)
        td_bad = self.run_helper("teardown", *common, "--confirm", plan_sha, "--ack", ACK)
        self.assertEqual(td_bad.returncode, 2)
        td_sha = json.loads(td_bad.stdout)["planSha256"]
        self.assertNotEqual(td_sha, plan_sha)

        td_ok = self.run_helper("teardown", *common, "--confirm", td_sha, "--ack", ACK)
        self.assertEqual(td_ok.returncode, 0, td_ok.stdout + td_ok.stderr)
        self.assertEqual(json.loads(td_ok.stdout)["status"], "torn-down")
        self.assertIn(f"ip route flush table {tbl}", self.ip_log.read_text(encoding="utf-8"))
        self.assertIn(f"nft delete table inet {pdoc['nftTable']}", self.nft_log.read_text(encoding="utf-8"))

    def test_tor_and_thunderbolt_kernel_confinement_plans(self) -> None:
        # Tor kernel kill-switch permits ONLY loopback SOCKS5 endpoint for the session cgroup
        tor_pl = self.run_helper(
            "plan", "--profile", "tor-main", "--kind", "tor",
            "--cgroup", "user.slice/synapse-shell-tor.scope",
            "--socks-host", "127.0.0.1", "--socks-port", "9050", "--format", "json",
        )
        self.assertEqual(tor_pl.returncode, 0, tor_pl.stderr)
        tdoc = json.loads(tor_pl.stdout)
        self.assertIn("oifname \"lo\" ip daddr 127.0.0.1 tcp dport 9050 accept", tdoc["nftRuleset"])
        self.assertIn("socket cgroupv2 level 2 \"user.slice/synapse-shell-tor.scope\" drop", tdoc["nftRuleset"])

        # Thunderbolt IPv6 link-local with zone ID creates isolated -6 table + confinement
        tb_pl = self.run_helper(
            "plan", "--profile", "tb-desk", "--kind", "thunderbolt",
            "--cgroup", "user.slice/synapse-shell-tb.scope",
            "--interface", "thunderbolt0", "--peer", "fe80::2%thunderbolt0", "--format", "json",
        )
        self.assertEqual(tb_pl.returncode, 0, tb_pl.stderr)
        bdoc = json.loads(tb_pl.stdout)
        self.assertFalse(bdoc["touchesGlobalMainTable"])
        first_argv = bdoc["operations"][0]["argv"]
        self.assertEqual(first_argv[:5], ["ip", "-6", "route", "replace", "fe80::2"])
        self.assertIn("oifname != \"thunderbolt0\" drop", bdoc["nftRuleset"])

    def test_rejects_unsafe_interfaces_cgroups_and_non_loopback_tor(self) -> None:
        bad_cases = [
            ("plan", "--profile", "p1", "--kind", "vpn", "--cgroup", "user.slice/a", "--interface", "eth0"),
            ("plan", "--profile", "p2", "--kind", "thunderbolt", "--cgroup", "user.slice/a", "--interface", "thunderbolt0", "--peer", "fe80::1"),
            ("plan", "--profile", "p3", "--kind", "tor", "--cgroup", "../escape", "--socks-host", "127.0.0.1"),
            ("plan", "--profile", "p4", "--kind", "tor", "--cgroup", "user.slice/a", "--socks-host", "10.0.0.1"),
            ("plan", "--profile", "p5", "--kind", "wlan", "--cgroup", "user.slice/a", "--interface", "eth0"),
            ("plan", "--profile", "p6", "--kind", "wlan", "--cgroup", "user.slice/a", "--interface", "wlan1", "--gateway", "bad-gw"),
        ]
        for args in bad_cases:
            with self.subTest(args=args):
                self.assertEqual(self.run_helper(*args).returncode, 2)

    def test_wlan_secondary_interface_policy_table_and_killswitch(self) -> None:
        common = [
            "--profile", "wlan-sec", "--kind", "wlan",
            "--cgroup", "user.slice/synapse-shell-wlan2.scope",
            "--interface", "wlan1", "--gateway", "192.168.2.1", "--format", "json",
        ]
        pl = self.run_helper("plan", *common)
        self.assertEqual(pl.returncode, 0, pl.stderr)
        pdoc = json.loads(pl.stdout)
        self.assertEqual(pdoc["profileKind"], "wlan")
        self.assertFalse(pdoc["touchesGlobalMainTable"])
        self.assertIn("oifname != \"wlan1\" drop", pdoc["nftRuleset"])
        sha = pdoc["planSha256"]

        ap = self.run_helper("apply", *common, "--confirm", sha, "--ack", ACK)
        self.assertEqual(ap.returncode, 0, ap.stdout + ap.stderr)
        tbl = str(pdoc["tableId"])
        ip_lines = self.ip_log.read_text(encoding="utf-8").splitlines()
        self.assertIn(f"ip route replace default via 192.168.2.1 dev wlan1 onlink table {tbl}", ip_lines)
        self.assertFalse(any("table main" in l or "table 254" in l for l in ip_lines))

        td_pl = json.loads(self.run_helper("plan", "--profile", "wlan-sec", "--kind", "wlan",
                                           "--cgroup", "user.slice/synapse-shell-wlan2.scope",
                                           "--interface", "wlan1", "--gateway", "192.168.2.1",
                                           "--format", "json").stdout)
        self.assertTrue(len(td_pl["planSha256"]) == 64)


if __name__ == "__main__":
    p = argparse.ArgumentParser(add_help=False)
    p.add_argument("--helper-bin", type=Path)
    ns, rest = p.parse_known_args()
    if ns.helper_bin:
        HELPER_BIN = ns.helper_bin
    sys.argv = [sys.argv[0], *rest]
    unittest.main()
