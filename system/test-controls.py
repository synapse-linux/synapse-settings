#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Finite Bluetooth controls against a fresh synthetic bus, never host hardware."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import time
import unittest
from jsonschema import Draft202012Validator

ROOT = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('control_base', ROOT / 'test-core.py')
base = importlib.util.module_from_spec(spec)
spec.loader.exec_module(base)
Gio, GLib, ADAPTER = base.Gio, base.GLib, base.ADAPTER
DEVICE = ADAPTER + '/dev_AA_BB_CC_DD_EE_77'
ACTIONS = ['connect', 'disconnect', 'trust', 'untrust', 'radio-on', 'radio-off']

class ControlFixture(base.Fixture):
    def __init__(self):
        super().__init__()
        self.connection.unregister_object(self.registrations.pop())
        self.register(ADAPTER, '''<interface name="org.bluez.Adapter1">
          <method name="StartDiscovery"/><method name="StopDiscovery"/>
          <property name="Powered" type="b" access="readwrite"/>
        </interface>''')
        self.register(DEVICE, '''<interface name="org.bluez.Device1">
          <method name="Connect"/><method name="Disconnect"/>
          <property name="Trusted" type="b" access="readwrite"/>
        </interface>''')

    def reset(self):
        super().reset()
        self.paired, self.connected, self.trusted, self.blocked = True, False, False, False
        self.address = 'AA:BB:CC:DD:EE:77'
        self.adapter_address = '11:22:33:44:55:66'
        self.address_type = 'public'
        self.power_state = None
        self.missing = set()
        self.mode = 'normal'
        self.reads = 0
        self.drift_at = 0
        self.reply_sources = []
        self.other_adapter = False

    def setup_action(self, action):
        self.connected = action == 'disconnect'
        self.trusted = action == 'untrust'
        self.powered = action != 'radio-on'

    def objects(self):
        adapter = {'Alias': GLib.Variant('s', 'Fixture adapter'), 'Address': GLib.Variant('s', self.adapter_address),
            'Powered': GLib.Variant('b', self.powered), 'Discovering': GLib.Variant('b', False)}
        if self.power_state is not None: adapter['PowerState'] = GLib.Variant('s', self.power_state)
        device = {'Alias': GLib.Variant('s', 'Fixture device'), 'Adapter': GLib.Variant('o', ADAPTER),
            'Address': GLib.Variant('s', self.address), 'AddressType': GLib.Variant('s', self.address_type),
            'Paired': GLib.Variant('b', self.paired), 'Connected': GLib.Variant('b', self.connected),
            'Trusted': GLib.Variant('b', self.trusted), 'Blocked': GLib.Variant('b', self.blocked)}
        for key in self.missing: device.pop(key, None)
        objects = {ADAPTER: {'org.bluez.Adapter1': adapter}, DEVICE: {'org.bluez.Device1': device}}
        if self.other_adapter:
            other = '/org/bluez/hci1'
            second = dict(adapter, Address=GLib.Variant('s', '11:22:33:44:55:88'), Alias=GLib.Variant('s', 'Other adapter'), Powered=GLib.Variant('b', True))
            if 'PowerState' in second: second['PowerState'] = GLib.Variant('s', 'on')
            objects[other] = {'org.bluez.Adapter1': second}
            objects[other+'/dev_AA_BB_CC_DD_EE_99'] = {'org.bluez.Device1': dict(device, Adapter=GLib.Variant('o', other),
                Address=GLib.Variant('s', 'AA:BB:CC:DD:EE:99'), Connected=GLib.Variant('b', True))}
        return objects

    def alter_after_write(self):
        if self.mode == 'address': self.address = 'AA:BB:CC:DD:EE:88'
        if self.mode == 'address-type': self.address_type = 'random'
        if self.mode == 'adapter-address': self.adapter_address = '11:22:33:44:55:77'
        if self.mode in ('remove', 'remove-adapter'):
            self.connection.emit_signal(None, '/', 'org.freedesktop.DBus.ObjectManager', 'InterfacesRemoved',
                GLib.Variant('(oas)', (DEVICE if self.mode == 'remove' else ADAPTER,
                    ['org.bluez.Device1'] if self.mode == 'remove' else ['org.bluez.Adapter1'])))
        if self.mode in ('owner-loss', 'owner-restart'):
            self.name('org.bluez', False)
            if self.mode == 'owner-restart': self.name('org.bluez', True)
        if self.mode in ('remove-battery', 'foreign-remove'):
            connection = self.connection
            if self.mode == 'foreign-remove':
                connection = Gio.DBusConnection.new_for_address_sync(os.environ['DBUS_SESSION_BUS_ADDRESS'],
                    Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)
            connection.emit_signal(None, '/', 'org.freedesktop.DBus.ObjectManager', 'InterfacesRemoved',
                GLib.Variant('(oas)', (DEVICE, ['org.bluez.Battery1'] if self.mode == 'remove-battery' else ['org.bluez.Device1'])))
            if connection is not self.connection: connection.flush_sync(None); connection.close_sync(None)

    def get(self, connection, sender, path, interface, prop):
        if prop == 'Powered': return GLib.Variant('b', self.powered)
        if prop == 'Trusted': return GLib.Variant('b', self.trusted)
        return super().get(connection, sender, path, interface, prop)

    def set(self, connection, sender, path, interface, prop, value):
        assert (path, interface, prop) in [(ADAPTER, 'org.bluez.Adapter1', 'Powered'), (DEVICE, 'org.bluez.Device1', 'Trusted')]
        self.calls.append([prop, value.unpack()])
        if self.mode == 'denied': return False
        if self.mode != 'mismatch':
            if prop == 'Powered':
                self.powered = value.unpack()
                if self.power_state is not None: self.power_state = 'on' if self.powered else 'off'
            else: self.trusted = value.unpack()
        self.alter_after_write()
        return True

    def method(self, connection, sender, path, interface, method, params, invocation):
        if method == 'GetManagedObjects':
            self.reads += 1
            if self.reads == self.drift_at: self.trusted = not self.trusted
            invocation.return_value(GLib.Variant('(a{oa{sa{sv}}})', (self.objects(),)))
        elif method in ('Connect', 'Disconnect'):
            assert path == DEVICE and interface == 'org.bluez.Device1' and params.unpack() == ()
            self.calls.append([method])
            if self.mode == 'denied':
                invocation.return_dbus_error('org.bluez.Error.NotReady', 'Synthetic denial')
                return
            if self.mode == 'timeout': return  # never completes; no external device operation
            if self.mode != 'mismatch': self.connected = method == 'Connect'
            self.alter_after_write()
            if self.mode == 'late-error': invocation.return_dbus_error('org.bluez.Error.Failed', 'Synthetic error after state change')
            elif self.mode == 'delay':
                self.reply_sources.append(GLib.timeout_add(350, lambda: (invocation.return_value(None), False)[1]))
            else: invocation.return_value(None)
        else:
            super().method(connection, sender, path, interface, method, params, invocation)

class ControlsTests(unittest.TestCase):
    def setUp(self): F.reset()
    def run_core(self, *args, code=0, text=False, locale='C.UTF-8'):
        env = dict(os.environ, SYNAPSE_SYSTEM_TEST_BUS=os.environ['DBUS_SESSION_BUS_ADDRESS'], LC_ALL=locale)
        p = subprocess.run([CORE, *PREFIX, 'bluetooth', *args], input=b'', capture_output=True, env=env, timeout=30)
        self.assertEqual(p.returncode, code, (p.stdout, p.stderr))
        if text: return p.stdout
        self.assertFalse(p.stderr, p.stderr)
        doc = json.loads(p.stdout)
        name = 'inventory.schema.json' if doc['schema'].endswith('inventory/v1') else 'control.schema.json'
        Draft202012Validator(json.loads((ROOT/name).read_text())).validate(doc)
        for raw in [b'AA:BB:CC', b'11:22:33', b'/org/', b':1.']:
            self.assertNotIn(raw, p.stdout)
        self.assertLess(len(p.stdout), 4096)
        return doc
    def row(self, action):
        rows = self.run_core('inventory', '--format', 'json')['items']
        return next(r for r in rows if r['kind'] == ('adapter' if action.startswith('radio-') else 'device'))
    def plan(self, row, action, code=0):
        return self.run_core('control-plan', row['id'], action, '--format', 'json', code=code)
    def apply(self, row, action, plan, code=0):
        return self.run_core('control-apply', row['id'], action, '--confirm', plan['confirmation'], '--format', 'json', code=code)
    def test_each_action_requires_plan_then_one_call_and_readback(self):
        calls = [['Connect'], ['Disconnect'], ['Trusted', True], ['Trusted', False], ['Powered', True], ['Powered', False]]
        for action, expected in zip(ACTIONS, calls):
            with self.subTest(action=action):
                F.reset(); F.setup_action(action)
                row = self.row(action)
                self.assertIn(action, row['controls'])
                plan = self.plan(row, action)
                self.assertEqual(F.calls, [])
                self.assertFalse(plan['attempted'])
                self.assertEqual(plan['observed'], plan['original'])
                result = self.apply(row, action, plan)
                self.assertEqual(result['status'], 'applied')
                self.assertEqual(result['observed'], result['requested'])
                self.assertEqual(F.calls, [expected])
                self.apply(row, action, plan, code=4)  # changed state invalidates old plan
                self.assertEqual(F.calls, [expected])
    def test_wrong_token_and_cross_action_are_nonmutating(self):
        row = self.row('connect'); plan = self.plan(row, 'connect')
        self.apply(row, 'connect', dict(plan, confirmation='0'*64), code=4)
        self.apply(row, 'trust', plan, code=4)
        self.assertEqual(F.calls, [])
    def test_stale_target_adapter_address_type_and_second_snapshot(self):
        for attr, value in [('connected', True), ('trusted', True), ('blocked', True), ('paired', False), ('powered', False),
                            ('address_type', 'random'), ('adapter_address', '11:22:33:44:55:99')]:
            with self.subTest(attr=attr):
                F.reset(); row = self.row('connect'); plan = self.plan(row, 'connect'); setattr(F, attr, value)
                self.apply(row, 'connect', plan, code=4)
                self.assertEqual(F.calls, [])
        F.reset(); row = self.row('connect'); plan = self.plan(row, 'connect'); F.drift_at = F.reads + 2
        self.apply(row, 'connect', plan, code=4)
        self.assertEqual(F.calls, [])
    def test_unpaired_blocked_missing_and_radio_off_do_not_connect_or_trust(self):
        for patch in [{'paired': False}, {'blocked': True}, {'missing': {'Blocked'}}, {'missing': {'Adapter'}}, {'missing': {'AddressType'}}]:
            F.reset()
            for k, v in patch.items(): setattr(F, k, v)
            row = self.row('connect')
            for action in ['connect', 'trust']:
                self.assertNotIn(action, row['controls']); self.plan(row, action, code=3)
            self.assertEqual(F.calls, [])
        F.reset(); F.powered = False
        row = self.row('connect'); self.plan(row, 'connect', code=3)
        F.reset(); F.missing = {'Trusted'}
        row = self.row('trust')
        self.assertNotIn('trust', row['controls'])
        self.assertIsNone(self.plan(row, 'trust', code=3)['observed'])
    def test_untrust_is_allowed_offline_and_does_not_disconnect(self):
        F.trusted = True; F.connected = True; F.paired = False; F.powered = False
        row = self.row('untrust'); plan = self.plan(row, 'untrust')
        self.apply(row, 'untrust', plan)
        self.assertTrue(F.connected); self.assertFalse(F.trusted)
        self.assertEqual(F.calls, [['Trusted', False]])
    def test_radio_state_optional_blocked_and_transition(self):
        for state in ['off-blocked', 'off-enabling', 'on-disabling']:
            F.reset(); F.powered = False; F.power_state = state
            row = self.row('radio-on')
            self.assertEqual(row['radioState'], state); self.assertEqual(row['controls'], [])
            self.plan(row, 'radio-on', code=3); self.assertEqual(F.calls, [])
        F.reset(); F.powered = False
        row = self.row('radio-on'); self.assertEqual(row['radioState'], 'unknown')
        self.assertEqual(row['controls'], ['radio-on'])
        F.adapter_address = ''
        self.assertEqual(self.row('radio-on')['controls'], [])
    def test_provider_denial_and_success_without_readback_are_uncertain(self):
        for action in ACTIONS:
            for mode in ['denied', 'mismatch']:
                with self.subTest(action=action, mode=mode):
                    F.reset(); F.setup_action(action); row = self.row(action); plan = self.plan(row, action); F.mode = mode
                    result = self.apply(row, action, plan, code=1)
                    self.assertEqual(result['status'], 'uncertain'); self.assertFalse(result['applied'])
                    self.assertEqual(len(F.calls), 1)
        F.reset(); row = self.row('connect'); plan = self.plan(row, 'connect'); F.mode = 'late-error'
        result = self.apply(row, 'connect', plan, code=1)
        self.assertTrue(result['observed']); self.assertFalse(result['applied'])
    def test_timeout_is_bounded_and_never_disconnects(self):
        row = self.row('connect'); plan = self.plan(row, 'connect'); F.mode = 'timeout'; start = time.monotonic()
        self.apply(row, 'connect', plan, code=1)
        self.assertLess(time.monotonic() - start, 14); self.assertEqual(F.calls, [['Connect']])
    def test_owner_loss_removal_and_identity_change_during_call(self):
        for mode in ['owner-loss', 'owner-restart', 'remove', 'remove-adapter', 'address', 'address-type', 'adapter-address']:
            with self.subTest(mode=mode):
                F.reset(); row = self.row('connect'); plan = self.plan(row, 'connect'); F.mode = mode
                try:
                    result = self.apply(row, 'connect', plan, code=1)
                    self.assertIsNone(result['observed']); self.assertEqual(F.calls, [['Connect']])
                finally:
                    if mode == 'owner-loss': F.name('org.bluez', True)
    def test_unrelated_interface_and_foreign_sender_do_not_invalidate(self):
        for mode in ['remove-battery', 'foreign-remove']:
            F.reset(); F.connected = True
            row = self.row('disconnect'); plan = self.plan(row, 'disconnect'); F.mode = mode
            self.apply(row, 'disconnect', plan)
            self.assertEqual(F.calls, [['Disconnect']])
    def test_scope_count_and_radio_semantics(self):
        F.connected = True; F.power_state = 'on'; F.other_adapter = True
        row = next(r for r in self.run_core('inventory', '--format', 'json')['items'] if r['label'] == 'Fixture adapter')
        plan = self.plan(row, 'radio-off')
        self.assertEqual(plan['connectedDevices'], 1)
        self.apply(row, 'radio-off', plan)
        self.assertEqual(F.calls, [['Powered', False]])
        other = next(r for r in self.run_core('inventory', '--format', 'json')['items'] if r['label'] == 'Other adapter')
        self.assertEqual(other['state'], 'on')
    def test_no_provider_is_not_started(self):
        F.name('org.bluez', False)
        try:
            result = self.run_core('control-plan', 'a'*64, 'connect', '--format', 'json', code=3)
            self.assertEqual(result['reason'], 'provider-unavailable'); self.assertFalse(result['attempted'])
        finally: F.name('org.bluez', True)
        self.assertEqual(F.calls, [])
    def test_invalid_cli_and_no_credential_channel(self):
        for args in [('control-plan', 'a'*64, 'forget'), ('control-plan', 'a'*64, 'Connect'),
                     ('control-plan', 'a'*64, 'connect', '--json'), ('control-apply', 'a'*64, 'connect'),
                     ('control-apply', 'a'*64, 'connect', '--confirm', 'b'*64, '--channel-fd', '3'),
                     ('control-plan', '../bad', 'connect'), ('control-plan', 'a'*64, 'connect;sh')]:
            self.run_core(*args, code=2, text=True)
        self.assertEqual(F.calls, [])
    def test_all_pinned_console_locales_identical(self):
        row = self.row('trust')
        for fmt in ['text', 'json']:
            expected = self.run_core('control-plan', row['id'], 'trust', '--format', fmt, text=True)
            for locale in json.loads((ROOT/'locales.json').read_text())['locales']:
                self.assertEqual(expected, self.run_core('control-plan', row['id'], 'trust', '--format', fmt, text=True, locale=locale['synapseId']))
        self.assertEqual(F.calls, [])

if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--core', required=True)
    parser.add_argument('--public', action='store_true')
    args, rest = parser.parse_known_args()
    CORE, PREFIX = str(Path(args.core).resolve()), ['system'] if args.public else []
    F = ControlFixture()
    try: unittest.main(argv=[__file__, *rest], verbosity=2)
    finally: F.close()
