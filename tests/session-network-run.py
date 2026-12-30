#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""End-to-end test suite for per-session isolated network connections (VPN, Thunderbolt, Tor, Direct)."""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import socket
import stat
import subprocess
import sys
import tempfile
import threading
import unittest

import gi
gi.require_version("Gio", "2.0")
gi.require_version("GLib", "2.0")
from gi.repository import Gio, GLib  # noqa: E402

SETTINGS_BIN = Path("build/synapse-settings-test")
QT_TEST_BIN: Path | None = None

NM_XML = """
<node>
  <interface name="org.freedesktop.NetworkManager">
    <property name="ActiveConnections" type="ao" access="read"/>
  </interface>
</node>
"""

NM_SETTINGS_XML = """
<node>
  <interface name="org.freedesktop.NetworkManager.Settings">
    <method name="ListConnections">
      <arg direction="out" type="ao" name="connections"/>
    </method>
  </interface>
</node>
"""

NM_CONN_XML = """
<node>
  <interface name="org.freedesktop.NetworkManager.Settings.Connection">
    <method name="GetSettings">
      <arg direction="out" type="a{sa{sv}}" name="settings"/>
    </method>
  </interface>
</node>
"""

NM_ACTIVE_XML = """
<node>
  <interface name="org.freedesktop.NetworkManager.Connection.Active">
    <property name="Connection" type="o" access="read"/>
  </interface>
</node>
"""


class FakeSocks5Server:
    """Minimal real RFC 1928/1929 SOCKS5 loopback responder for read-only Tor probes."""

    def __init__(self, reply_method: int = 0x02) -> None:
        self.reply_method = reply_method
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(16)
        self.sock.settimeout(0.2)
        self.port = self.sock.getsockname()[1]
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._serve, daemon=True)
        self._thread.start()

    def _serve(self) -> None:
        while not self._stop.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with conn:
                conn.settimeout(1.0)
                try:
                    data = conn.recv(16)
                    if len(data) >= 3 and data[0] == 0x05:
                        conn.sendall(bytes([0x05, self.reply_method]))
                except OSError:
                    pass

    def close(self) -> None:
        self._stop.set()
        try:
            self.sock.close()
        except OSError:
            pass
        self._thread.join(timeout=2.0)


class FakeNetworkManagerVpnService:
    """Minimal D-Bus mock exposing one active WireGuard VPN and one disconnected OpenVPN."""

    def __init__(self) -> None:
        self.loop = GLib.MainLoop()
        self.ready = threading.Event()
        self.conns = {
            "/org/freedesktop/NetworkManager/Settings/1": {
                "id": "Work WireGuard",
                "type": "wireguard",
                "interface-name": "wg0",
                "active": True,
            },
            "/org/freedesktop/NetworkManager/Settings/2": {
                "id": "Backup OpenVPN",
                "type": "vpn",
                "interface-name": "tun0",
                "active": False,
            },
        }
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()
        if not self.ready.wait(timeout=5.0):
            raise RuntimeError("Fake NM D-Bus service failed to acquire bus name")

    def _run(self) -> None:
        bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
        nm_info = Gio.DBusNodeInfo.new_for_xml(NM_XML).interfaces[0]
        set_info = Gio.DBusNodeInfo.new_for_xml(NM_SETTINGS_XML).interfaces[0]
        conn_info = Gio.DBusNodeInfo.new_for_xml(NM_CONN_XML).interfaces[0]
        act_info = Gio.DBusNodeInfo.new_for_xml(NM_ACTIVE_XML).interfaces[0]

        bus.register_object(
            "/org/freedesktop/NetworkManager", nm_info, None, self._nm_get_prop, None
        )
        bus.register_object(
            "/org/freedesktop/NetworkManager/Settings", set_info, self._settings_call, None, None
        )
        for path in self.conns:
            bus.register_object(path, conn_info, self._conn_call, None, None)
        bus.register_object(
            "/org/freedesktop/NetworkManager/ActiveConnection/1",
            act_info, None, self._active_get_prop, None,
        )

        def on_acquired(_conn, _name):
            self.ready.set()

        Gio.bus_own_name_on_connection(
            bus, "org.freedesktop.NetworkManager",
            Gio.BusNameOwnerFlags.NONE, on_acquired, None,
        )
        self.loop.run()

    def _nm_get_prop(self, _conn, _sender, _path, _iface, prop):
        if prop == "ActiveConnections":
            return GLib.Variant("ao", ["/org/freedesktop/NetworkManager/ActiveConnection/1"])
        return None

    def _active_get_prop(self, _conn, _sender, _path, _iface, prop):
        if prop == "Connection":
            return GLib.Variant("o", "/org/freedesktop/NetworkManager/Settings/1")
        return None

    def _settings_call(self, _conn, _sender, _path, _iface, method, _params, inv):
        if method == "ListConnections":
            inv.return_value(GLib.Variant("(ao)", (list(self.conns.keys()),)))

    def _conn_call(self, _conn, _sender, path, _iface, method, _params, inv):
        if method == "GetSettings":
            c = self.conns[path]
            inner = {
                "id": GLib.Variant("s", c["id"]),
                "type": GLib.Variant("s", c["type"]),
                "interface-name": GLib.Variant("s", c["interface-name"]),
            }
            inv.return_value(GLib.Variant("(a{sa{sv}})", ({"connection": inner},)))

    def stop(self) -> None:
        GLib.idle_add(self.loop.quit)
        self._thread.join(timeout=2.0)


def make_sysfs_net(root: Path, ifaces: dict[str, tuple[str, int, str]]) -> Path:
    sys_net = root / "sys_net"
    for name, (operstate, mtu, flags) in ifaces.items():
        d = sys_net / name
        d.mkdir(parents=True, exist_ok=True)
        (d / "operstate").write_text(operstate + "\n", encoding="utf-8")
        (d / "mtu").write_text(f"{mtu}\n", encoding="utf-8")
        (d / "flags").write_text(flags + "\n", encoding="utf-8")
    return sys_net


class SessionNetworkIsolationTests(unittest.TestCase):
    nm_service: FakeNetworkManagerVpnService
    tor_ok: FakeSocks5Server
    tor_bad: FakeSocks5Server

    @classmethod
    def setUpClass(cls) -> None:
        cls.nm_service = FakeNetworkManagerVpnService()
        cls.tor_ok = FakeSocks5Server(reply_method=0x02)
        cls.tor_bad = FakeSocks5Server(reply_method=0xFF)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.tor_ok.close()
        cls.tor_bad.close()
        cls.nm_service.stop()

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="synapse-snet-")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.state_dir = self.root / "state"
        self.sys_net = make_sysfs_net(
            self.root,
            {
                "wg0": ("unknown", 1420, "0x1091"),        # WireGuard UP (IFF_UP)
                "tun0": ("down", 1500, "0x1090"),          # OpenVPN DOWN
                "thunderbolt0": ("up", 65520, "0x1103"),   # Thunderbolt UP
                "tb1": ("down", 1500, "0x1002"),           # Thunderbolt DOWN
                "wlan0": ("up", 1500, "0x1003"),           # Primary WLAN UP
                "wlan1": ("up", 1500, "0x1003"),           # Secondary Dual-WLAN UP
                "wlan2": ("down", 1500, "0x1002"),         # Secondary WLAN DOWN
                "eth0": ("up", 1500, "0x1103"),            # Regular NIC (ignored for VPN/TB/WLAN)
            },
        )

    def base_env(self) -> dict[str, str]:
        env = dict(os.environ)
        env["LC_ALL"] = "C"
        env["SYNAPSE_SETTINGS_SESSION_NET_STATE_DIR"] = str(self.state_dir)
        env["SYNAPSE_SETTINGS_TEST_SYS_NET"] = str(self.sys_net)
        env["SYNAPSE_SETTINGS_TEST_DBUS_SESSION"] = "1"
        return env

    def run_cli(self, *args: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [str(SETTINGS_BIN), "network", "session", *args],
            env=self.base_env(),
            capture_output=True,
            text=True,
            timeout=15,
        )

    def setup_standard_profiles(self) -> None:
        # 1. Connected VPN (Work WireGuard + wg0)
        self.assertEqual(self.run_cli(
            "profile-add", "--id", "corp-vpn", "--kind", "vpn", "--label", "Work VPN",
            "--vpn-service", "Work WireGuard", "--interface", "wg0", "--format", "json",
        ).returncode, 0)
        # 2. Disconnected VPN (Backup OpenVPN + tun0)
        self.assertEqual(self.run_cli(
            "profile-add", "--id", "vpn-down", "--kind", "vpn", "--label", "Backup VPN",
            "--vpn-service", "Backup OpenVPN", "--interface", "tun0", "--format", "json",
        ).returncode, 0)
        # 3. Connected Thunderbolt with zone-qualified IPv6 link-local & MTU hint
        self.assertEqual(self.run_cli(
            "profile-add", "--id", "tb-desk", "--kind", "thunderbolt", "--label", "Desk TB",
            "--interface", "thunderbolt0", "--peer", "fe80::2%thunderbolt0", "--mtu", "65520",
            "--format", "json",
        ).returncode, 0)
        # 4. Disconnected Thunderbolt
        self.assertEqual(self.run_cli(
            "profile-add", "--id", "tb-down", "--kind", "thunderbolt", "--label", "Unplugged TB",
            "--interface", "tb1", "--peer", "169.254.10.2", "--format", "json",
        ).returncode, 0)
        # 5. Live Tor SOCKS5h profile (mock RFC 1929 server)
        self.assertEqual(self.run_cli(
            "profile-add", "--id", "tor-main", "--kind", "tor", "--label", "Tor Isolated",
            "--socks-host", "127.0.0.1", "--socks-port", str(self.tor_ok.port), "--format", "json",
        ).returncode, 0)
        # 6. Unavailable Tor profile (handshake fails)
        self.assertEqual(self.run_cli(
            "profile-add", "--id", "tor-down", "--kind", "tor", "--label", "Tor Broken",
            "--socks-host", "127.0.0.1", "--socks-port", str(self.tor_bad.port), "--format", "json",
        ).returncode, 0)
        # 7. Secondary Dual-WLAN profile (wlan1 connected)
        self.assertEqual(self.run_cli(
            "profile-add", "--id", "wlan-sec", "--kind", "wlan", "--label", "Secondary WLAN",
            "--interface", "wlan1", "--gateway", "192.168.2.1", "--format", "json",
        ).returncode, 0)
        # 8. Disconnected Secondary WLAN profile (wlan2 down)
        self.assertEqual(self.run_cli(
            "profile-add", "--id", "wlan-down", "--kind", "wlan", "--label", "Offline WLAN",
            "--interface", "wlan2", "--format", "json",
        ).returncode, 0)

    def test_discovery_reports_vpn_thunderbolt_and_tor(self) -> None:
        self.setup_standard_profiles()
        res = self.run_cli("discover", "--format", "json")
        self.assertEqual(res.returncode, 0, res.stderr)
        doc = json.loads(res.stdout)
        self.assertEqual(doc["schema"], "synapse.settings.session-network/v1")
        self.assertFalse(doc["physicalProximityAuthenticates"])
        self.assertFalse(doc["kernelEnforced"])

        vpns = {(v["name"], v["source"]): v["availability"] for v in doc["vpnServices"]}
        self.assertEqual(vpns[("Work WireGuard", "networkmanager")], "connected")
        self.assertEqual(vpns[("Backup OpenVPN", "networkmanager")], "disconnected")
        self.assertEqual(vpns[("wg0", "kernel-interface")], "connected")
        self.assertEqual(vpns[("tun0", "kernel-interface")], "disconnected")

        tbs = {t["interface"]: t for t in doc["thunderboltInterfaces"]}
        self.assertEqual(tbs["thunderbolt0"]["availability"], "connected")
        self.assertEqual(tbs["thunderbolt0"]["mtu"], 65520)
        self.assertEqual(tbs["tb1"]["availability"], "disconnected")
        self.assertNotIn("eth0", tbs)

        wlans = {w["interface"]: w for w in doc["wlanInterfaces"]}
        self.assertEqual(wlans["wlan0"]["availability"], "connected")
        self.assertEqual(wlans["wlan0"]["role"], "primary")
        self.assertEqual(wlans["wlan1"]["availability"], "connected")
        self.assertEqual(wlans["wlan1"]["role"], "secondary")
        self.assertEqual(wlans["wlan2"]["availability"], "disconnected")
        self.assertNotIn("eth0", wlans)

        tors = {t["port"]: t for t in doc["torEndpoints"]}
        self.assertEqual(tors[self.tor_ok.port]["availability"], "connected")
        self.assertTrue(tors[self.tor_ok.port]["rfc1929Supported"])
        self.assertEqual(tors[self.tor_bad.port]["availability"], "unavailable")

        store_file = self.state_dir / "session-network.json"
        self.assertEqual(stat.S_IMODE(store_file.stat().st_mode), 0o600)

    def test_parallel_shells_isolation_and_rfc1929_stream_separation(self) -> None:
        self.setup_standard_profiles()
        self.assertEqual(self.run_cli("assign", "--session", "shell-work", "--profile", "corp-vpn", "--window", "win-1").returncode, 0)
        self.assertEqual(self.run_cli("assign", "--session", "shell-tor-1", "--profile", "tor-main", "--window", "win-2").returncode, 0)
        self.assertEqual(self.run_cli("assign", "--session", "shell-tor-2", "--profile", "tor-main", "--window", "win-3").returncode, 0)
        self.assertEqual(self.run_cli("assign", "--session", "shell-direct", "--profile", "direct", "--window", "win-4").returncode, 0)
        self.assertEqual(self.run_cli("assign", "--session", "shell-tb", "--profile", "tb-desk", "--window", "win-5").returncode, 0)
        self.assertEqual(self.run_cli("assign", "--session", "shell-wlan2", "--profile", "wlan-sec", "--window", "win-6").returncode, 0)

        r_work = json.loads(self.run_cli("resolve", "--session", "shell-work", "--format", "json").stdout)
        r_tor1 = json.loads(self.run_cli("resolve", "--session", "shell-tor-1", "--format", "json").stdout)
        r_tor2 = json.loads(self.run_cli("resolve", "--session", "shell-tor-2", "--format", "json").stdout)
        r_dir = json.loads(self.run_cli("resolve", "--session", "shell-direct", "--format", "json").stdout)
        r_tb = json.loads(self.run_cli("resolve", "--session", "shell-tb", "--format", "json").stdout)
        r_wl2 = json.loads(self.run_cli("resolve", "--session", "shell-wlan2", "--format", "json").stdout)

        self.assertTrue(r_work["admitted"])
        self.assertEqual(r_work["availability"], "connected")
        self.assertTrue(r_tor1["admitted"])
        self.assertEqual(r_tor1["dnsMode"], "socks5h-remote-atyp03")
        self.assertEqual(r_tor1["atyp"], "0x03")
        self.assertTrue(r_tor2["admitted"])
        self.assertNotEqual(r_tor1["rfc1929UserHash"], r_tor2["rfc1929UserHash"])
        self.assertTrue(r_dir["admitted"])
        self.assertTrue(r_tb["admitted"])
        self.assertFalse(r_tb["physicalProximityAuthenticates"])
        self.assertTrue(r_wl2["admitted"])
        self.assertEqual(r_wl2["profileKind"], "wlan")
        self.assertEqual(r_wl2["isolationMechanism"], "interface-bind-guard")

        # Real exec wrapper verifies per-process env isolation without touching host routing
        env_bin = "/usr/bin/env"
        e_tor1 = self.run_cli("exec", "--session", "shell-tor-1", "--", env_bin)
        e_tor2 = self.run_cli("exec", "--session", "shell-tor-2", "--", env_bin)
        e_work = self.run_cli("exec", "--session", "shell-work", "--", env_bin)
        e_dir = self.run_cli("exec", "--session", "shell-direct", "--", env_bin)
        e_wl2 = self.run_cli("exec", "--session", "shell-wlan2", "--", env_bin)
        self.assertEqual(e_tor1.returncode, 0, e_tor1.stderr)
        self.assertEqual(e_tor2.returncode, 0, e_tor2.stderr)
        self.assertEqual(e_work.returncode, 0, e_work.stderr)
        self.assertEqual(e_dir.returncode, 0, e_dir.stderr)
        self.assertEqual(e_wl2.returncode, 0, e_wl2.stderr)

        def parse_env(text: str) -> dict[str, str]:
            out = {}
            for line in text.splitlines():
                if "=" in line:
                    k, v = line.split("=", 1)
                    out[k] = v
            return out

        m_tor1, m_tor2 = parse_env(e_tor1.stdout), parse_env(e_tor2.stdout)
        m_work, m_dir = parse_env(e_work.stdout), parse_env(e_dir.stdout)
        m_wl2 = parse_env(e_wl2.stdout)
        self.assertTrue(m_tor1["ALL_PROXY"].startswith("socks5h://syn-"))
        self.assertTrue(m_tor2["ALL_PROXY"].startswith("socks5h://syn-"))
        self.assertNotEqual(m_tor1["ALL_PROXY"], m_tor2["ALL_PROXY"])
        self.assertEqual(m_tor1["NO_PROXY"], "")
        self.assertEqual(m_work["SYNAPSE_NET_INTERFACE"], "wg0")
        self.assertEqual(m_wl2["SYNAPSE_NET_INTERFACE"], "wlan1")
        self.assertEqual(m_wl2["SYNAPSE_NET_GATEWAY"], "192.168.2.1")
        self.assertEqual(m_wl2["SYNAPSE_NET_PROFILE_KIND"], "wlan")
        self.assertNotIn("ALL_PROXY", m_work)
        self.assertNotIn("ALL_PROXY", m_dir)
        self.assertNotIn("ALL_PROXY", m_wl2)

    def test_fail_closed_blocks_disconnected_vpn_thunderbolt_and_tor(self) -> None:
        self.setup_standard_profiles()
        for sid, pid, exp_avail in [
            ("s-vpn-down", "vpn-down", "disconnected"),
            ("s-tb-down", "tb-down", "disconnected"),
            ("s-tor-down", "tor-down", "unavailable"),
            ("s-wlan-down", "wlan-down", "disconnected"),
        ]:
            with self.subTest(profile=pid):
                self.assertEqual(self.run_cli("assign", "--session", sid, "--profile", pid).returncode, 0)
                res = self.run_cli("resolve", "--session", sid, "--format", "json")
                self.assertEqual(res.returncode, 3)
                doc = json.loads(res.stdout)
                self.assertFalse(doc["admitted"])
                self.assertTrue(doc["failClosed"])
                self.assertEqual(doc["availability"], exp_avail)

                ex = self.run_cli("exec", "--session", sid, "--", "/usr/bin/env")
                self.assertEqual(ex.returncode, 3)

    def test_onion_exclusivity_and_tor_local_mdns_lan_blocking(self) -> None:
        self.setup_standard_profiles()
        self.run_cli("assign", "--session", "s-tor", "--profile", "tor-main")
        self.run_cli("assign", "--session", "s-vpn", "--profile", "corp-vpn")
        self.run_cli("assign", "--session", "s-dir", "--profile", "direct")
        self.run_cli("assign", "--session", "s-tb", "--profile", "tb-desk")

        # .onion allowed ONLY on Tor
        ok_onion = self.run_cli("check-dest", "--session", "s-tor", "--host", "examplev3address.onion", "--format", "json")
        self.assertEqual(ok_onion.returncode, 0, ok_onion.stderr)
        self.assertEqual(json.loads(ok_onion.stdout)["atyp"], "0x03")

        for non_tor in ("s-vpn", "s-dir", "s-tb"):
            with self.subTest(non_tor=non_tor):
                bad = self.run_cli("check-dest", "--session", non_tor, "--host", "examplev3address.onion", "--format", "json")
                self.assertEqual(bad.returncode, 3)
                self.assertEqual(json.loads(bad.stdout)["reason"], "onion-requires-tor-profile")

        # Tor blocks loopback / RFC1918 / link-local / mDNS / IPv6 ULA / IPv4-mapped IPv6
        blocked_hosts = [
            "127.0.0.1", "10.0.0.5", "172.16.0.1", "172.31.255.254",
            "192.168.1.1", "169.254.1.1", "localhost", "api.localhost",
            "nas.local", "::1", "[::1]", "fe80::1", "fe80::1%eth0",
            "fd00::1", "::ffff:127.0.0.1", "::ffff:192.168.1.50",
        ]
        for h in blocked_hosts:
            with self.subTest(blocked=h):
                r = self.run_cli("check-dest", "--session", "s-tor", "--host", h, "--format", "json")
                self.assertEqual(r.returncode, 3, f"{h} should be blocked on Tor")
                self.assertEqual(json.loads(r.stdout)["reason"], "tor-local-destination-blocked")

        # Explicit allow-local-exception opt-in permits local destination
        self.assertEqual(self.run_cli(
            "profile-add", "--id", "tor-exc", "--kind", "tor", "--label", "Tor Local Exc",
            "--socks-host", "127.0.0.1", "--socks-port", str(self.tor_ok.port),
            "--allow-local-exception",
        ).returncode, 0)
        self.run_cli("assign", "--session", "s-tor-exc", "--profile", "tor-exc")
        exc_ok = self.run_cli("check-dest", "--session", "s-tor-exc", "--host", "192.168.1.1", "--format", "json")
        self.assertEqual(exc_ok.returncode, 0)

    def test_profile_validation_rejects_invalid_tb_vpn_tor_inputs(self) -> None:
        bad_cases = [
            # IPv6 fe80:: without mandatory %zone
            ("profile-add", "--id", "b1", "--kind", "thunderbolt", "--label", "Bad",
             "--interface", "thunderbolt0", "--peer", "fe80::1"),
            # Non-link-local IP on Thunderbolt
            ("profile-add", "--id", "b2", "--kind", "thunderbolt", "--label", "Bad",
             "--interface", "thunderbolt0", "--peer", "8.8.8.8"),
            # Out-of-range MTU
            ("profile-add", "--id", "b3", "--kind", "thunderbolt", "--label", "Bad",
             "--interface", "thunderbolt0", "--mtu", "500"),
            # Non-thunderbolt interface
            ("profile-add", "--id", "b4", "--kind", "thunderbolt", "--label", "Bad",
             "--interface", "eth0"),
            # Non-VPN interface
            ("profile-add", "--id", "b5", "--kind", "vpn", "--label", "Bad",
             "--interface", "eth0"),
            # Non-loopback Tor proxy host
            ("profile-add", "--id", "b6", "--kind", "tor", "--label", "Bad",
             "--socks-host", "192.168.1.5", "--socks-port", "9050"),
            # Non-wireless interface on wlan profile
            ("profile-add", "--id", "b7", "--kind", "wlan", "--label", "Bad",
             "--interface", "eth0"),
            # Invalid gateway on wlan profile
            ("profile-add", "--id", "b8", "--kind", "wlan", "--label", "Bad",
             "--interface", "wlan1", "--gateway", "not-an-ip"),
        ]
        for args in bad_cases:
            with self.subTest(args=args):
                self.assertEqual(self.run_cli(*args).returncode, 2)

    def test_qt6_session_network_adapter(self) -> None:
        if QT_TEST_BIN is None:
            self.skipTest("Qt test binary not supplied")
        self.setup_standard_profiles()
        env = self.base_env()
        env["TEST_SETTINGS_BIN"] = str(SETTINGS_BIN)
        env["QT_QPA_PLATFORM"] = "offscreen"
        res = subprocess.run([str(QT_TEST_BIN)], env=env, capture_output=True, text=True, timeout=20)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)


if __name__ == "__main__":
    p = argparse.ArgumentParser(add_help=False)
    p.add_argument("--settings-bin", type=Path)
    p.add_argument("--qt-test-bin", type=Path)
    ns, rest = p.parse_known_args()
    if ns.settings_bin:
        SETTINGS_BIN = ns.settings_bin
    if ns.qt_test_bin:
        QT_TEST_BIN = ns.qt_test_bin
    sys.argv = [sys.argv[0], *rest]
    unittest.main()
