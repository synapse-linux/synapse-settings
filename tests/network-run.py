#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Real D-Bus (dbus-run-session) test suite for synapse-settings network C11 core."""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import threading
import unittest

import gi
gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib

SETTINGS_BIN = Path("build/synapse-settings-test")

NM_XML = """
<node>
  <interface name="org.freedesktop.NetworkManager">
    <method name="GetAllDevices"><arg type="ao" direction="out"/></method>
    <method name="ActivateConnection">
      <arg type="o" direction="in"/><arg type="o" direction="in"/><arg type="o" direction="in"/>
      <arg type="o" direction="out"/>
    </method>
    <method name="AddAndActivateConnection">
      <arg type="a{sa{sv}}" direction="in"/><arg type="o" direction="in"/><arg type="o" direction="in"/>
      <arg type="o" direction="out"/><arg type="o" direction="out"/>
    </method>
    <property name="Version" type="s" access="read"/>
    <property name="State" type="u" access="read"/>
    <property name="Connectivity" type="u" access="read"/>
    <property name="WirelessEnabled" type="b" access="readwrite"/>
    <property name="WirelessHardwareEnabled" type="b" access="read"/>
    <property name="ActiveConnections" type="ao" access="read"/>
  </interface>
</node>
"""

SETTINGS_XML = """
<node>
  <interface name="org.freedesktop.NetworkManager.Settings">
    <method name="ListConnections"><arg type="ao" direction="out"/></method>
  </interface>
</node>
"""

CONN_XML = """
<node>
  <interface name="org.freedesktop.NetworkManager.Settings.Connection">
    <method name="GetSettings"><arg type="a{sa{sv}}" direction="out"/></method>
    <method name="Update"><arg type="a{sa{sv}}" direction="in"/></method>
    <method name="Delete"/>
  </interface>
</node>
"""

ACTIVE_XML = """
<node>
  <interface name="org.freedesktop.NetworkManager.Connection.Active">
    <property name="Connection" type="o" access="read"/>
  </interface>
</node>
"""

DEV_XML = """
<node>
  <interface name="org.freedesktop.NetworkManager.Device">
    <method name="Disconnect"/>
    <property name="Interface" type="s" access="read"/>
    <property name="DeviceType" type="u" access="read"/>
    <property name="State" type="u" access="read"/>
    <property name="ActiveConnection" type="o" access="read"/>
    <property name="Ip4Config" type="o" access="read"/>
  </interface>
</node>
"""

WIFI_XML = """
<node>
  <interface name="org.freedesktop.NetworkManager.Device.Wireless">
    <method name="GetAllAccessPoints"><arg type="ao" direction="out"/></method>
    <method name="RequestScan"><arg type="a{sv}" direction="in"/></method>
    <property name="ActiveAccessPoint" type="o" access="read"/>
  </interface>
</node>
"""

AP_XML = """
<node>
  <interface name="org.freedesktop.NetworkManager.AccessPoint">
    <property name="Ssid" type="ay" access="read"/>
    <property name="Strength" type="y" access="read"/>
    <property name="Flags" type="u" access="read"/>
    <property name="WpaFlags" type="u" access="read"/>
    <property name="RsnFlags" type="u" access="read"/>
  </interface>
</node>
"""

IP4_XML = """
<node>
  <interface name="org.freedesktop.NetworkManager.IP4Config">
    <property name="AddressData" type="aa{sv}" access="read"/>
  </interface>
</node>
"""


class FakeNetworkManager:
    def __init__(self) -> None:
        self.conn: Gio.DBusConnection | None = None
        self.loop = GLib.MainLoop()
        self.regs: list[int] = []
        self.owner_id = 0
        self.ready = threading.Event()
        self.thread: threading.Thread | None = None

        self.wireless_enabled = True
        self.wireless_hw_enabled = True
        self.scans = 0
        self.last_psk: str | None = None
        self.active_conns = ["/org/freedesktop/NetworkManager/ActiveConnection/1"]
        self.active_map = {
            "/org/freedesktop/NetworkManager/ActiveConnection/1": "/org/freedesktop/NetworkManager/Settings/1",
        }
        self.dev_state = {
            "/org/freedesktop/NetworkManager/Devices/1": 100,
            "/org/freedesktop/NetworkManager/Devices/2": 30,
        }
        self.active_ap = "/"
        self.profiles = {
            "/org/freedesktop/NetworkManager/Settings/1": {
                "uuid": "11111111-1111-1111-1111-111111111111",
                "id": "Wired Lab",
                "type": "802-3-ethernet",
                "autoconnect": True,
            },
            "/org/freedesktop/NetworkManager/Settings/2": {
                "uuid": "22222222-2222-2222-2222-222222222222",
                "id": "Corp WireGuard",
                "type": "wireguard",
                "autoconnect": False,
            },
        }
        self.aps = {
            "/org/freedesktop/NetworkManager/AccessPoint/1": {
                "ssid": b"SynapseLab5G",
                "strength": 88,
                "flags": 1,
                "wpa": 0,
                "rsn": 256,
            },
            "/org/freedesktop/NetworkManager/AccessPoint/2": {
                "ssid": b"GuestOpen",
                "strength": 45,
                "flags": 0,
                "wpa": 0,
                "rsn": 0,
            },
        }

    def start(self) -> None:
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.thread.start()
        assert self.ready.wait(5.0), "FakeNetworkManager failed to acquire D-Bus name"

    def stop(self) -> None:
        if self.owner_id:
            Gio.bus_unown_name(self.owner_id)
        if self.conn:
            for r in self.regs:
                self.conn.unregister_object(r)
        self.loop.quit()
        if self.thread:
            self.thread.join(timeout=3.0)

    def _run(self) -> None:
        self.conn = Gio.bus_get_sync(Gio.BusType.SESSION, None)
        self._register_all()
        self.owner_id = Gio.bus_own_name_on_connection(
            self.conn,
            "org.freedesktop.NetworkManager",
            Gio.BusNameOwnerFlags.NONE,
            lambda *_a: self.ready.set(),
            None,
        )
        self.loop.run()

    def _reg(self, path: str, xml: str, method_cb, get_cb, set_cb=None) -> None:
        info = Gio.DBusNodeInfo.new_for_xml(xml).interfaces[0]
        reg_id = self.conn.register_object(path, info, method_cb, get_cb, set_cb)
        self.regs.append(reg_id)

    def _register_all(self) -> None:
        self._reg("/org/freedesktop/NetworkManager", NM_XML, self._nm_method, self._nm_get, self._nm_set)
        self._reg("/org/freedesktop/NetworkManager/Settings", SETTINGS_XML, self._settings_method, None)
        for p in list(self.profiles.keys()):
            self._reg(p, CONN_XML, self._conn_method, None)
        for p in ("/org/freedesktop/NetworkManager/ActiveConnection/1",
                  "/org/freedesktop/NetworkManager/ActiveConnection/2",
                  "/org/freedesktop/NetworkManager/ActiveConnection/3"):
            self._reg(p, ACTIVE_XML, None, self._active_get)
        for d in ("/org/freedesktop/NetworkManager/Devices/1",
                  "/org/freedesktop/NetworkManager/Devices/2"):
            self._reg(d, DEV_XML, self._dev_method, self._dev_get)
        self._reg("/org/freedesktop/NetworkManager/Devices/2", WIFI_XML, self._wifi_method, self._wifi_get)
        for ap in list(self.aps.keys()):
            self._reg(ap, AP_XML, None, self._ap_get)
        self._reg("/org/freedesktop/NetworkManager/IP4Config/1", IP4_XML, None, self._ip4_get)

    def _nm_get(self, _c, _s, _p, _i, prop):
        if prop == "Version": return GLib.Variant("s", "1.52.0")
        if prop == "State": return GLib.Variant("u", 70)
        if prop == "Connectivity": return GLib.Variant("u", 4)
        if prop == "WirelessEnabled": return GLib.Variant("b", self.wireless_enabled)
        if prop == "WirelessHardwareEnabled": return GLib.Variant("b", self.wireless_hw_enabled)
        if prop == "ActiveConnections": return GLib.Variant("ao", self.active_conns)
        return None

    def _nm_set(self, _c, _s, _p, _i, prop, val):
        if prop == "WirelessEnabled":
            self.wireless_enabled = bool(val.unpack())
            return True
        return False

    def _nm_method(self, _c, _s, _p, _i, method, params, inv):
        if method == "GetAllDevices":
            inv.return_value(GLib.Variant("(ao)", ([
                "/org/freedesktop/NetworkManager/Devices/1",
                "/org/freedesktop/NetworkManager/Devices/2",
            ],)))
        elif method == "ActivateConnection":
            cpath, _dev, _spec = params.unpack()
            ac = "/org/freedesktop/NetworkManager/ActiveConnection/2"
            self.active_map[ac] = cpath
            if ac not in self.active_conns:
                self.active_conns.append(ac)
            inv.return_value(GLib.Variant("(o)", (ac,)))
        elif method == "AddAndActivateConnection":
            settings_dict, dev_path, ap_path = params.unpack()
            sec = settings_dict.get("802-11-wireless-security", {})
            self.last_psk = sec.get("psk")
            self.dev_state[dev_path] = 100
            self.active_ap = ap_path
            new_c = "/org/freedesktop/NetworkManager/Settings/3"
            ac = "/org/freedesktop/NetworkManager/ActiveConnection/3"
            self.active_map[ac] = new_c
            if ac not in self.active_conns:
                self.active_conns.append(ac)
            inv.return_value(GLib.Variant("(oo)", (new_c, ac)))

    def _settings_method(self, _c, _s, _p, _i, method, _params, inv):
        if method == "ListConnections":
            inv.return_value(GLib.Variant("(ao)", (list(self.profiles.keys()),)))

    def _conn_method(self, _c, _s, path, _i, method, params, inv):
        if method == "GetSettings":
            prof = self.profiles[path]
            out = {
                "connection": {
                    "uuid": GLib.Variant("s", prof["uuid"]),
                    "id": GLib.Variant("s", prof["id"]),
                    "type": GLib.Variant("s", prof["type"]),
                    "autoconnect": GLib.Variant("b", prof["autoconnect"]),
                }
            }
            inv.return_value(GLib.Variant("(a{sa{sv}})", (out,)))
        elif method == "Update":
            upd = params.unpack()[0].get("connection", {})
            if "autoconnect" in upd:
                self.profiles[path]["autoconnect"] = bool(upd["autoconnect"])
            inv.return_value(None)
        elif method == "Delete":
            self.profiles.pop(path, None)
            inv.return_value(None)

    def _active_get(self, _c, _s, path, _i, prop):
        if prop == "Connection":
            return GLib.Variant("o", self.active_map.get(path, "/"))
        return None

    def _dev_get(self, _c, _s, path, _i, prop):
        is_eth = path.endswith("/1")
        if prop == "Interface": return GLib.Variant("s", "enp3s0" if is_eth else "wlan0")
        if prop == "DeviceType": return GLib.Variant("u", 1 if is_eth else 2)
        if prop == "State": return GLib.Variant("u", self.dev_state[path])
        if prop == "ActiveConnection":
            return GLib.Variant("o", "/org/freedesktop/NetworkManager/ActiveConnection/1" if is_eth else "/")
        if prop == "Ip4Config":
            return GLib.Variant("o", "/org/freedesktop/NetworkManager/IP4Config/1" if is_eth else "/")
        return None

    def _dev_method(self, _c, _s, path, _i, method, _params, inv):
        if method == "Disconnect":
            self.dev_state[path] = 30
            inv.return_value(None)

    def _wifi_get(self, _c, _s, _p, _i, prop):
        if prop == "ActiveAccessPoint":
            return GLib.Variant("o", self.active_ap)
        return None

    def _wifi_method(self, _c, _s, _p, _i, method, _params, inv):
        if method == "GetAllAccessPoints":
            inv.return_value(GLib.Variant("(ao)", (list(self.aps.keys()),)))
        elif method == "RequestScan":
            self.scans += 1
            inv.return_value(None)

    def _ap_get(self, _c, _s, path, _i, prop):
        ap = self.aps[path]
        if prop == "Ssid": return GLib.Variant("ay", list(ap["ssid"]))
        if prop == "Strength": return GLib.Variant("y", ap["strength"])
        if prop == "Flags": return GLib.Variant("u", ap["flags"])
        if prop == "WpaFlags": return GLib.Variant("u", ap["wpa"])
        if prop == "RsnFlags": return GLib.Variant("u", ap["rsn"])
        return None

    def _ip4_get(self, _c, _s, _p, _i, prop):
        if prop == "AddressData":
            return GLib.Variant("aa{sv}", [{"address": GLib.Variant("s", "192.168.5.42"), "prefix": GLib.Variant("u", 24)}])
        return None


class SettingsNetworkTests(unittest.TestCase):
    def run_net(self, *args: str, stdin_text: str | None = None) -> subprocess.CompletedProcess[str]:
        env = dict(os.environ)
        env["LC_ALL"] = "C"
        env["SYNAPSE_SETTINGS_TEST_NM_BUS"] = "session"
        return subprocess.run(
            [str(SETTINGS_BIN), "network", *args],
            env=env,
            input=stdin_text,
            capture_output=True,
            text=True,
            timeout=15,
        )

    def test_01_unavailable_without_nm_service(self) -> None:
        res = self.run_net("status", "--format", "json")
        self.assertEqual(res.returncode, 0, res.stderr)
        doc = json.loads(res.stdout)
        self.assertEqual(doc["schema"], "synapse.settings.network/v1")
        self.assertEqual(doc["status"], "unavailable")
        self.assertFalse(doc["manager"]["available"])

    def test_02_full_network_lifecycle_over_real_dbus(self) -> None:
        nm = FakeNetworkManager()
        nm.start()
        self.addCleanup(nm.stop)

        # 1. Status inventory (Ethernet + Wi-Fi + VPN + APs)
        st = json.loads(self.run_net("status", "--format", "json").stdout)
        self.assertEqual(st["status"], "ok")
        self.assertTrue(st["manager"]["available"])
        self.assertEqual(st["manager"]["version"], "1.52.0")
        self.assertEqual(len(st["devices"]), 2)
        eth = next(d for d in st["devices"] if d["kind"] == "ethernet")
        wifi = next(d for d in st["devices"] if d["kind"] == "wifi")
        self.assertEqual(eth["ipv4"], "192.168.5.42")
        self.assertEqual(len(st["wifiNetworks"]), 2)
        secured_ap = next(a for a in st["wifiNetworks"] if a["ssid"] == "SynapseLab5G")
        self.assertTrue(secured_ap["secured"])
        wg = next(p for p in st["profiles"] if p["kind"] == "wireguard")
        self.assertFalse(wg["active"])

        # 2. Explicit Wi-Fi scan
        scan = self.run_net("scan", "--device", wifi["id"], "--format", "json")
        self.assertEqual(scan.returncode, 0, scan.stderr)
        self.assertEqual(nm.scans, 1)

        # 3. Connect secured Wi-Fi with secret via stdin only (never in stdout/JSON!)
        plan_ap = json.loads(self.run_net("plan", "--action", "connect-wifi",
                                          "--target", secured_ap["id"], "--format", "json").stdout)
        self.assertTrue(plan_ap["plan"]["requiresSecret"])
        sha = plan_ap["plan"]["planSha256"]

        # Without --secret-stdin -> rejected
        no_sec = self.run_net("apply", "--action", "connect-wifi", "--target", secured_ap["id"],
                              "--confirm", sha, "--ack", "synapse-settings/network/v1", "--format", "json")
        self.assertEqual(no_sec.returncode, 2)
        self.assertEqual(json.loads(no_sec.stdout)["status"], "rejected")

        # With --secret-stdin -> applied, secret reaches NM D-Bus and never leaks to stdout
        secret = "SuperSecretSynapsePass123"
        app_ap = self.run_net("apply", "--action", "connect-wifi", "--target", secured_ap["id"],
                              "--secret-stdin", "--confirm", sha, "--ack", "synapse-settings/network/v1",
                              "--format", "json", stdin_text=secret + "\n")
        self.assertEqual(app_ap.returncode, 0, app_ap.stderr + app_ap.stdout)
        self.assertNotIn(secret, app_ap.stdout)
        self.assertNotIn(secret, app_ap.stderr)
        self.assertEqual(nm.last_psk, secret)
        ap_after = json.loads(app_ap.stdout)
        self.assertEqual(ap_after["status"], "applied")
        self.assertTrue(next(a for a in ap_after["wifiNetworks"] if a["id"] == secured_ap["id"])["active"])

        # 4. Activate WireGuard VPN profile & set autoconnect
        plan_wg = json.loads(self.run_net("plan", "--action", "connect-profile",
                                          "--target", wg["id"], "--format", "json").stdout)
        # Missing --ack rejected
        no_ack = self.run_net("apply", "--action", "connect-profile", "--target", wg["id"],
                              "--confirm", plan_wg["plan"]["planSha256"], "--format", "json")
        self.assertEqual(no_ack.returncode, 2)
        ok_wg = self.run_net("apply", "--action", "connect-profile", "--target", wg["id"],
                             "--confirm", plan_wg["plan"]["planSha256"],
                             "--ack", "synapse-settings/network/v1", "--format", "json")
        self.assertEqual(ok_wg.returncode, 0, ok_wg.stderr)
        self.assertTrue(next(p for p in json.loads(ok_wg.stdout)["profiles"] if p["id"] == wg["id"])["active"])

        plan_ac = json.loads(self.run_net("plan", "--action", "set-autoconnect",
                                          "--target", wg["id"], "--value", "true", "--format", "json").stdout)
        ok_ac = self.run_net("apply", "--action", "set-autoconnect", "--target", wg["id"],
                             "--value", "true", "--confirm", plan_ac["plan"]["planSha256"],
                             "--ack", "synapse-settings/network/v1", "--format", "json")
        self.assertEqual(ok_ac.returncode, 0, ok_ac.stderr)
        self.assertTrue(next(p for p in json.loads(ok_ac.stdout)["profiles"] if p["id"] == wg["id"])["autoconnect"])

        # 5. Wi-Fi toggle + TOCTOU rejection check
        plan_tog = json.loads(self.run_net("plan", "--action", "wifi-toggle",
                                           "--target", "wireless", "--value", "false", "--format", "json").stdout)
        nm.wireless_enabled = False  # Mutate behind plan's back -> TOCTOU must reject!
        toctou = self.run_net("apply", "--action", "wifi-toggle", "--target", "wireless",
                              "--value", "false", "--confirm", plan_tog["plan"]["planSha256"],
                              "--ack", "synapse-settings/network/v1", "--format", "json")
        self.assertEqual(toctou.returncode, 2)
        self.assertEqual(json.loads(toctou.stdout)["status"], "rejected")

        # 6. Forget profile & disconnect device
        plan_fg = json.loads(self.run_net("plan", "--action", "forget-profile",
                                          "--target", wg["id"], "--format", "json").stdout)
        ok_fg = self.run_net("apply", "--action", "forget-profile", "--target", wg["id"],
                             "--confirm", plan_fg["plan"]["planSha256"],
                             "--ack", "synapse-settings/network/v1", "--format", "json")
        self.assertEqual(ok_fg.returncode, 0, ok_fg.stderr)
        self.assertEqual(len(json.loads(ok_fg.stdout)["profiles"]), 1)

        plan_dc = json.loads(self.run_net("plan", "--action", "disconnect-device",
                                          "--target", eth["id"], "--format", "json").stdout)
        ok_dc = self.run_net("apply", "--action", "disconnect-device", "--target", eth["id"],
                             "--confirm", plan_dc["plan"]["planSha256"],
                             "--ack", "synapse-settings/network/v1", "--format", "json")
        self.assertEqual(ok_dc.returncode, 0, ok_dc.stderr)
        self.assertEqual(next(d for d in json.loads(ok_dc.stdout)["devices"] if d["id"] == eth["id"])["state"], "disconnected")


if __name__ == "__main__":
    p = argparse.ArgumentParser(add_help=False)
    p.add_argument("--settings-bin", type=Path)
    p.add_argument("--serve-for", type=str)
    ns, rest = p.parse_known_args()
    if ns.settings_bin:
        SETTINGS_BIN = ns.settings_bin
    if ns.serve_for:
        # Host FakeNetworkManager for a child Qt6 QTest binary on the same dbus-run-session
        nm = FakeNetworkManager()
        nm.start()
        try:
            res = subprocess.run([ns.serve_for, *rest], env={**os.environ, "SYNAPSE_SETTINGS_TEST_NM_BUS": "session"})
            raise SystemExit(res.returncode)
        finally:
            nm.stop()
    sys.argv = [sys.argv[0], *rest]
    unittest.main()
