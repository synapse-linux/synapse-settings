#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Real C core against synthetic providers on a private bus, never the host bus."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile
import threading
import signal
import time
import unittest
import gi
from jsonschema import Draft202012Validator

gi.require_version('Gio', '2.0')
from gi.repository import Gio, GLib

PPD = 'org.freedesktop.UPower.PowerProfiles'
PPATH = '/org/freedesktop/UPower/PowerProfiles'
ADAPTER = '/org/bluez/hci0'
SESSION = '/org/freedesktop/login1/session/auto'

class Fixture:
    def __init__(self):
        self.connection = Gio.bus_get_sync(Gio.BusType.SESSION, None)
        names = self.connection.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus',
            'org.freedesktop.DBus', 'ListNames', None, GLib.VariantType.new('(as)'),
            Gio.DBusCallFlags.NO_AUTO_START, 2000, None).unpack()[0]
        assert set(names) == {'org.freedesktop.DBus', self.connection.get_unique_name()}, 'Refusing a non-empty bus'
        self.loop = GLib.MainLoop()
        self.thread = threading.Thread(target=self.loop.run, daemon=True)
        self.tmp = tempfile.TemporaryDirectory(prefix='settings-core-')
        self.root = Path(self.tmp.name)
        self.device = self.root / 'backlight' / 'fixture_backlight'
        self.device.mkdir(parents=True)
        self.registrations = []
        self.subscription = self.connection.signal_subscribe('org.freedesktop.DBus', 'org.freedesktop.DBus',
            'NameOwnerChanged', '/org/freedesktop/DBus', None, Gio.DBusSignalFlags.NONE, self.name_changed)
        self.reset()
        self.register(PPATH, f'''<interface name="{PPD}">
          <property name="ActiveProfile" type="s" access="readwrite"/>
          <property name="Profiles" type="aa{{sv}}" access="read"/>
          <property name="ActiveProfileHolds" type="aa{{sv}}" access="read"/>
        </interface>''')
        self.register(SESSION, '''<interface name="org.freedesktop.login1.Session">
          <property name="Active" type="b" access="read"/>
          <property name="Id" type="s" access="read"/>
          <method name="SetBrightness"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="u" direction="in"/></method>
        </interface>''')
        self.register('/', '''<interface name="org.freedesktop.DBus.ObjectManager">
          <method name="GetManagedObjects"><arg type="a{oa{sa{sv}}}" direction="out"/></method>
        </interface>''')
        self.register(ADAPTER, '''<interface name="org.bluez.Adapter1">
          <method name="StartDiscovery"/><method name="StopDiscovery"/>
        </interface>''')
        for name in [PPD, 'org.bluez', 'org.freedesktop.login1']:
            self.name(name, True)
        self.thread.start()

    def reset(self):
        self.profile = 'balanced'
        self.profiles = ['power-saver', 'balanced', 'performance']
        self.holds = []
        self.active = True
        self.session_id = 'fixture1'
        self.powered = True
        self.devices = 4
        self.mismatch = False
        self.restart_on_scan = False
        self.calls = []
        self.discovery_owners = set()
        self.label = '<b>Fixture speaker</b>'
        self.device.joinpath('max_brightness').write_text('1000\n')
        self.device.joinpath('brightness').write_text('400\n')

    def name(self, name, acquire):
        self.connection.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus',
            'org.freedesktop.DBus', 'RequestName' if acquire else 'ReleaseName',
            GLib.Variant('(su)', (name, 0)) if acquire else GLib.Variant('(s)', (name,)),
            GLib.VariantType.new('(u)'), Gio.DBusCallFlags.NO_AUTO_START, 2000, None)

    def register(self, path, xml):
        info = Gio.DBusNodeInfo.new_for_xml('<node>' + xml + '</node>').interfaces[0]
        self.registrations.append(self.connection.register_object_with_closures2(path, info, self.method, self.get, self.set))

    def get(self, connection, sender, path, interface, prop):
        if prop == 'ActiveProfile': return GLib.Variant('s', self.profile)
        if prop == 'Profiles': return GLib.Variant('aa{sv}', [{'Profile': GLib.Variant('s', p)} for p in self.profiles])
        if prop == 'ActiveProfileHolds': return GLib.Variant('aa{sv}', self.holds)
        if prop == 'Active': return GLib.Variant('b', self.active)
        if prop == 'Id': return GLib.Variant('s', self.session_id)
        raise AssertionError(prop)

    def set(self, connection, sender, path, interface, prop, value):
        assert interface == PPD and prop == 'ActiveProfile'
        self.calls.append(['profile', value.unpack()])
        if not self.mismatch: self.profile = value.unpack()
        return True

    def name_changed(self, connection, sender, path, interface, signal_name, params):
        name, old_owner, new_owner = params.unpack()
        if name.startswith(':') and not new_owner:
            self.discovery_owners.discard(name)

    def method(self, connection, sender, path, interface, method, params, invocation):
        if method == 'GetManagedObjects':
            objects = {ADAPTER: {'org.bluez.Adapter1': {
                'Alias': GLib.Variant('s', 'Fixture adapter'), 'Powered': GLib.Variant('b', self.powered),
                'Discovering': GLib.Variant('b', bool(self.discovery_owners))}}}
            for i in range(self.devices):
                objects[f'{ADAPTER}/dev_AA_BB_CC_DD_EE_{i:02X}'] = {'org.bluez.Device1': {
                    'Alias': GLib.Variant('s', self.label), 'Address': GLib.Variant('s', 'AA:BB:CC:DD:EE:FF'),
                    'Paired': GLib.Variant('b', i % 2 == 0), 'Connected': GLib.Variant('b', i == 0)}}
            invocation.return_value(GLib.Variant('(a{oa{sa{sv}}})', (objects,)))
        elif method == 'SetBrightness':
            subsystem, device, value = params.unpack()
            assert subsystem == 'backlight' and device == 'fixture_backlight'
            self.calls.append(['brightness', value])
            if not self.mismatch: self.device.joinpath('brightness').write_text(str(value) + '\n')
            invocation.return_value(None)
        elif method == 'StartDiscovery':
            self.calls.append(['scan-start'])
            self.discovery_owners.add(sender)
            if self.restart_on_scan:
                self.name('org.bluez', False)
            invocation.return_value(None)
        elif method == 'StopDiscovery':
            self.calls.append(['scan-stop'])
            self.discovery_owners.discard(sender)
            invocation.return_value(None)
        else:
            raise AssertionError(method)

    def close(self):
        self.loop.quit()
        self.thread.join(timeout=2)
        for registration in self.registrations: self.connection.unregister_object(registration)
        self.connection.signal_unsubscribe(self.subscription)
        self.tmp.cleanup()

class CoreTests(unittest.TestCase):
    def setUp(self):
        F.reset()
    def run_core(self, *args, code=0, text=False, extra_env=None):
        env = dict(os.environ, SYNAPSE_SYSTEM_TEST_BUS=os.environ['DBUS_SESSION_BUS_ADDRESS'],
            SYNAPSE_SYSTEM_TEST_BACKLIGHT=str(F.root / 'backlight'), LC_ALL='C.UTF-8')
        env.pop('DISPLAY', None)
        env.pop('WAYLAND_DISPLAY', None)
        env.update(extra_env or {})
        p = subprocess.run([CORE, *PREFIX, *args], stdin=subprocess.DEVNULL, capture_output=True,
            env=env, timeout=16, check=False)
        self.assertEqual(p.returncode, code, (p.stdout, p.stderr))
        if not text:
            self.assertFalse(p.stderr, p.stderr)
            result = json.loads(p.stdout)
            schema_file = 'inventory.schema.json' if result['schema'].endswith('inventory/v1') else 'transaction.schema.json'
            Draft202012Validator(json.loads(Path(__file__).with_name(schema_file).read_text())).validate(result)
            self.assertNotIn('AA:BB:CC', p.stdout.decode())
            self.assertNotIn('/org/', p.stdout.decode())
            return result
        return p.stdout, p.stderr
    def inventory(self, domain, code=0):
        return self.run_core(domain, 'inventory', '--format', 'json', code=code)
    def plan(self, domain, row, value):
        return self.run_core(domain, 'plan', row['id'], str(value), '--format', 'json')
    def apply(self, domain, row, value, plan, code=0):
        return self.run_core(domain, 'apply', row['id'], str(value), '--confirm', plan['confirmation'], '--format', 'json', code=code)
    def test_three_inventories_do_not_mutate(self):
        for d in ['bluetooth', 'display', 'power']:
            s = self.inventory(d)
            self.assertTrue(s['available'])
            self.assertEqual(len(s['revision']), 64)
        self.assertEqual(F.calls, [])
        self.assertEqual(len(self.inventory('bluetooth')['items']), 5)
    def test_cli_rejects_aliases_duplicates_and_bad_operands_before_bus(self):
        for args in [[], ['power'], ['power', 'inventory', '--json'], ['power', 'inventory', '--format', 'yaml'],
            ['power', 'inventory', '--format', 'json', '--format', 'json'], ['power', 'apply', 'a'*64, '1'],
            ['display', 'plan', '../bad', '10'], ['display', 'plan', 'a'*64, '-1']]:
            self.run_core(*args, code=2, text=True)
        self.assertEqual(F.calls, [])
    def test_help_and_version(self):
        self.assertIn(b'Usage:', self.run_core('--help', text=True)[0])
        self.assertIn(b'0.1.0-dev11', self.run_core('--version', text=True)[0])
    def test_console_locale_determinism(self):
        expected = self.run_core('power', 'inventory', text=True)
        locales = json.loads(Path(__file__).with_name('locales.json').read_text())['locales']
        for locale in [row['synapseId'] for row in locales]:
            self.assertEqual(expected, self.run_core('power', 'inventory', text=True, extra_env={'LC_ALL': locale}))
    def test_profile_plan_is_nonmutating_and_apply_reads_back(self):
        row = next(r for r in self.inventory('power')['items'] if r['label'] == 'power-saver')
        p = self.plan('power', row, 1)
        self.assertEqual(p['status'], 'planned')
        self.assertEqual(F.calls, [])
        self.assertEqual(self.apply('power', row, 1, p)['status'], 'applied')
        self.assertEqual(F.calls, [['profile', 'power-saver']])
        self.assertEqual(F.profile, 'power-saver')
    def test_stale_profile_and_wrong_ack_never_set(self):
        row = next(r for r in self.inventory('power')['items'] if r['label'] == 'performance')
        p = self.plan('power', row, 1)
        bad = dict(p, confirmation='0'*64)
        self.assertEqual(self.apply('power', row, 1, bad, code=4)['status'], 'conflict')
        F.profile = 'power-saver'
        self.assertEqual(self.apply('power', row, 1, p, code=4)['status'], 'conflict')
        self.assertEqual(F.calls, [])
    def test_profile_holds_and_unknown_profiles_fail_closed(self):
        F.holds = [{'ApplicationId': GLib.Variant('s', 'fixture'), 'Profile': GLib.Variant('s', 'balanced')}]
        inv = self.inventory('power')
        self.assertEqual(inv['reason'], 'profile-held')
        self.assertFalse(any(r['writable'] for r in inv['items']))
        F.holds = []
        F.profiles.append('turbo-future')
        self.assertFalse(self.inventory('power', code=3)['available'])
    def test_missing_provider_does_not_activate(self):
        F.name(PPD, False)
        try:
            self.assertEqual(self.inventory('power', code=3)['reason'], 'provider-unavailable')
        finally:
            F.name(PPD, True)
        self.assertEqual(F.calls, [])
    def test_brightness_applies_one_exact_device(self):
        row = self.inventory('display')['items'][0]
        self.assertEqual(row['level'], 40)
        p = self.plan('display', row, 65)
        self.assertEqual(F.calls, [])
        result = self.apply('display', row, 65, p)
        self.assertEqual(result['observed'], 65)
        self.assertEqual(F.calls, [['brightness', 650]])
    def test_brightness_external_change_and_hotplug_are_conflicts(self):
        row = self.inventory('display')['items'][0]
        p = self.plan('display', row, 65)
        F.device.joinpath('brightness').write_text('500\n')
        self.apply('display', row, 65, p, code=4)
        F.device.rename(F.device.with_name('retained_device'))
        F.device.mkdir()
        F.reset()
        try:
            # The retained old directory also invalidates the inventory cohort.
            self.apply('display', row, 65, p, code=3)
        finally:
            import shutil
            shutil.rmtree(F.device.with_name('retained_device'))
        self.assertEqual(F.calls, [])
    def test_session_change_invalidates_brightness_plan(self):
        row = self.inventory('display')['items'][0]
        p = self.plan('display', row, 65)
        F.session_id = 'fixture2'
        self.apply('display', row, 65, p, code=4)
        self.assertEqual(F.calls, [])
    def test_quantization_is_in_the_plan_and_readback(self):
        F.device.joinpath('max_brightness').write_text('3\n')
        F.device.joinpath('brightness').write_text('1\n')
        row = self.inventory('display')['items'][0]
        p = self.plan('display', row, 50)
        self.assertEqual(p['effective'], 67)
        result = self.apply('display', row, 50, p)
        self.assertEqual(result['observed'], 67)
    def test_invalid_percent_rejected_before_query(self):
        for value in ['0', '101', '2147483647']:
            self.run_core('display', 'plan', 'a'*64, value, code=2, text=True)
        self.assertEqual(F.calls, [])
    def test_embedded_nul_is_not_a_numeric_prefix(self):
        F.device.joinpath('brightness').write_bytes(b'50\x00ignored')
        self.inventory('display', code=3)
    def test_no_active_session_read_only(self):
        F.active = False
        inv = self.inventory('display')
        self.assertEqual(inv['reason'], 'session-unavailable')
        self.assertFalse(inv['items'][0]['writable'])
    def test_no_optimistic_success_or_retry(self):
        row = self.inventory('display')['items'][0]
        p = self.plan('display', row, 80)
        F.mismatch = True
        r = self.apply('display', row, 80, p, code=1)
        self.assertEqual(r['status'], 'uncertain')
        self.assertFalse(r['applied'])
        self.assertEqual(F.calls, [['brightness', 800]])
    def test_scan_lease_is_explicit_bounded_and_independent(self):
        row = next(r for r in self.inventory('bluetooth')['items'] if r['kind'] == 'adapter')
        F.discovery_owners.add(':fixture.other-client')
        p = self.plan('bluetooth', row, 1)
        self.assertEqual(F.calls, [])
        self.assertEqual(self.apply('bluetooth', row, 1, p)['status'], 'applied')
        self.assertEqual(F.calls, [['scan-start'], ['scan-stop']])
        self.assertEqual(F.discovery_owners, {':fixture.other-client'})
    def test_interrupted_scan_releases_only_its_client_lease(self):
        row = next(r for r in self.inventory('bluetooth')['items'] if r['kind'] == 'adapter')
        F.discovery_owners.add(':fixture.other-client')
        plan = self.plan('bluetooth', row, 1)
        env = dict(os.environ, SYNAPSE_SYSTEM_TEST_BUS=os.environ['DBUS_SESSION_BUS_ADDRESS'],
            SYNAPSE_SYSTEM_TEST_BACKLIGHT=str(F.root/'backlight'))
        p = subprocess.Popen([CORE, *PREFIX, 'bluetooth', 'apply', row['id'], '1', '--confirm', plan['confirmation'], '--format', 'json'],
            env=env, start_new_session=True, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic() + 3
            while ['scan-start'] not in F.calls and time.monotonic() < deadline: time.sleep(0.01)
            self.assertIn(['scan-start'], F.calls)
        finally:
            os.killpg(p.pid, signal.SIGKILL)
            p.communicate(timeout=3)
        deadline = time.monotonic() + 3
        while F.discovery_owners != {':fixture.other-client'} and time.monotonic() < deadline: time.sleep(0.01)
        self.assertEqual(F.discovery_owners, {':fixture.other-client'})
        self.assertNotIn(['scan-stop'], F.calls)
    def test_bluez_owner_loss_is_not_success(self):
        row = next(r for r in self.inventory('bluetooth')['items'] if r['kind'] == 'adapter')
        plan = self.plan('bluetooth', row, 1)
        F.restart_on_scan = True
        try:
            result = self.apply('bluetooth', row, 1, plan, code=1)
            self.assertEqual(result['status'], 'uncertain')
        finally:
            F.name('org.bluez', True)
    def test_off_radio_disables_scan_without_powering_it(self):
        F.powered = False
        self.assertFalse(any(r['writable'] for r in self.inventory('bluetooth')['items']))
        self.assertEqual(F.calls, [])
    def test_mac_alias_is_redacted_and_markup_is_only_data(self):
        self.assertTrue(any('<b>' in r['label'] for r in self.inventory('bluetooth')['items']))
        F.label = 'Device AA:BB:CC:DD:EE:FF'
        self.assertTrue(all('AA:' not in r['label'] for r in self.inventory('bluetooth')['items']))
    def test_inventory_limit_is_not_silent_truncation(self):
        F.devices = 49
        inv = self.inventory('bluetooth', code=3)
        self.assertEqual(inv['reason'], 'limit-exceeded')
        self.assertEqual(inv['items'], [])
    def test_sysfs_symlink_value_rejected(self):
        p = F.device / 'brightness'
        p.unlink()
        p.symlink_to(F.device / 'max_brightness')
        try:
            self.assertFalse(self.inventory('display', code=3)['available'])
        finally:
            p.unlink()
    def test_hold_limit(self):
        F.holds = [{} for _ in range(33)]
        inv = self.inventory('power', code=3)
        self.assertEqual(inv['holds'], 0)

if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--core', required=True)
    parser.add_argument('--primary', action='store_true')
    args, remaining = parser.parse_known_args()
    CORE = str(Path(args.core).resolve())
    PREFIX = ['system'] if args.primary else []
    assert os.environ.get('DBUS_SESSION_BUS_ADDRESS', '').startswith(('unix:path=/tmp/dbus-', 'unix:abstract=/tmp/dbus-')), 'Run under dbus-run-session'
    version = subprocess.check_output([CORE, *PREFIX, '--version'], timeout=3)
    assert b'(test-hooks)' in version, 'Refusing a production core'
    F = Fixture()
    try:
        program = unittest.main(argv=[__file__, *remaining], exit=False, verbosity=2)
        success = program.result.wasSuccessful()
    finally:
        F.close()
    raise SystemExit(0 if success else 1)
