#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""Explicit deletion against a synthetic ObjectManager only; no live bus or keys."""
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
spec = importlib.util.spec_from_file_location('forget_control', ROOT/'test-controls.py')
control = importlib.util.module_from_spec(spec); spec.loader.exec_module(control)
Gio, GLib, ADAPTER, DEVICE = control.Gio, control.GLib, control.ADAPTER, control.DEVICE

class ForgetFixture(control.ControlFixture):
    def __init__(self):
        super().__init__()
        self.connection.unregister_object(self.registrations.pop(3))
        self.register(ADAPTER, '''<interface name="org.bluez.Adapter1">
          <method name="StartDiscovery"/><method name="StopDiscovery"/>
          <method name="RemoveDevice"><arg type="o" direction="in"/></method>
          <property name="Powered" type="b" access="readwrite"/>
        </interface>''')
    def reset(self):
        super().reset()
        self.present = self.adapter_present = True
        self.target_path = DEVICE
        self.remove_at = self.signal_at = 0
        self.signal_kind = 'removed'
        self.same_address_other = False
        self.duplicate = False
        self.late_owner = None
    def objects(self):
        objects = super().objects()
        if self.same_address_other:
            for path, interfaces in objects.items():
                if path != DEVICE and 'org.bluez.Device1' in interfaces:
                    interfaces['org.bluez.Device1']['Address'] = GLib.Variant('s', self.address)
        device = objects.pop(DEVICE)
        if self.present: objects[self.target_path] = device
        if self.duplicate: objects[DEVICE+'_duplicate'] = device
        if not self.adapter_present: objects.pop(ADAPTER)
        return objects
    def removed(self, path=DEVICE, iface='org.bluez.Device1', connection=None):
        (connection or self.connection).emit_signal(None, '/', 'org.freedesktop.DBus.ObjectManager', 'InterfacesRemoved',
            GLib.Variant('(oas)', (path, [iface])))
    def added(self, connection=None):
        (connection or self.connection).emit_signal(None, '/', 'org.freedesktop.DBus.ObjectManager', 'InterfacesAdded',
            GLib.Variant('(oa{sa{sv}})', (DEVICE, {'org.bluez.Device1': {}})))
    def name_changed(self, connection, sender, path, interface, name, params):
        super().name_changed(connection, sender, path, interface, name, params)
        owner, old, new = params.unpack()
        if owner == self.late_owner and not new:
            self.present = False; self.removed(); self.late_owner = None
    def finish_remove(self, invocation):
        mode = self.mode
        if mode in ('mismatch', 'signal-only', 'battery-only'):
            if mode == 'signal-only': self.removed()
            if mode == 'battery-only': self.removed(iface='org.bluez.Battery1')
            invocation.return_value(None); return False
        self.present = False
        if mode == 'battery-then-remove': self.removed(iface='org.bluez.Battery1')
        if mode == 'other-device': self.removed(DEVICE+'_other')
        if mode != 'no-signal': self.removed()
        if mode == 'late-error':
            invocation.return_dbus_error('org.bluez.Error.Failed', 'Synthetic failure after removal'); return False
        if mode == 'owner-restart': self.name('org.bluez', False); self.name('org.bluez', True)
        if mode == 'owner-loss': self.name('org.bluez', False)
        if mode == 'adapter-loss': self.adapter_present = False; self.removed(ADAPTER, 'org.bluez.Adapter1')
        if mode == 'adapter-replaced': self.adapter_address = '11:22:33:44:55:99'
        if mode == 'radio-off': self.powered = False
        if mode in ('reappear', 'transient-reappear'):
            self.present = True; self.added()
            if mode == 'transient-reappear': self.present = False; self.removed()
        if mode == 'new-path': self.present = True; self.target_path = DEVICE+'_new'
        if mode == 'path-reused': self.present = True; self.address = 'AA:BB:CC:DD:EE:88'
        if mode == 'foreign':
            peer = Gio.DBusConnection.new_for_address_sync(os.environ['DBUS_SESSION_BUS_ADDRESS'],
                Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)
            self.added(peer); self.removed(ADAPTER, 'org.bluez.Adapter1', peer)
            peer.flush_sync(None); peer.close_sync(None)
        invocation.return_value(None)
        return False
    def method(self, connection, sender, path, interface, method, params, invocation):
        if method == 'GetManagedObjects':
            if self.reads+1 == self.remove_at: self.present = False; self.removed()
            if self.reads+1 == self.signal_at:
                if self.signal_kind == 'added': self.added()
                else: self.removed()
        if method != 'RemoveDevice':
            return super().method(connection, sender, path, interface, method, params, invocation)
        assert path == ADAPTER and interface == 'org.bluez.Adapter1' and params.unpack() == (DEVICE,)
        self.calls.append(['remove'])
        if self.mode == 'denied' or not self.powered:
            invocation.return_dbus_error('org.bluez.Error.NotReady', 'Synthetic denial')
        elif self.mode == 'timeout': pass
        elif self.mode == 'early-reply': self.late_owner = sender; invocation.return_value(None)
        elif self.mode == 'delay': GLib.timeout_add(350, lambda: self.finish_remove(invocation))
        else: self.finish_remove(invocation)

class ForgetTests(unittest.TestCase):
    def setUp(self): F.reset()
    def run_core(self, *args, code=0, text=False, locale='C.UTF-8'):
        env = dict(os.environ, SYNAPSE_SYSTEM_TEST_BUS=os.environ['DBUS_SESSION_BUS_ADDRESS'], LC_ALL=locale)
        p = subprocess.run([CORE, *PREFIX, 'bluetooth', *args], stdin=subprocess.DEVNULL, capture_output=True, env=env, timeout=30)
        self.assertEqual(p.returncode, code, (p.stdout, p.stderr))
        if text: return p.stdout
        self.assertFalse(p.stderr)
        doc = json.loads(p.stdout)
        schema = 'inventory.schema.json' if doc['schema'].endswith('inventory/v1') else 'forget.schema.json' if '.forget.' in doc['schema'] else 'control.schema.json'
        Draft202012Validator(json.loads((ROOT/schema).read_text())).validate(doc)
        self.assertLess(len(p.stdout), 8192)
        for raw in [b'AA:BB:CC', b'11:22:33', b'/org/', b':1.']: self.assertNotIn(raw, p.stdout)
        return doc
    def row(self):
        return next(r for r in self.run_core('inventory', '--format', 'json')['items'] if r['kind'] == 'device')
    def plan(self, row, code=0): return self.run_core('forget-plan', row['id'], '--format', 'json', code=code)
    def apply(self, row, plan, code=0): return self.run_core('forget-apply', row['id'], '--confirm', plan['confirmation'], '--format', 'json', code=code)
    def test_plan_does_not_mutate_and_apply_removes_once(self):
        for connected, paired in [(False, True), (True, True), (False, False)]:
            F.reset(); F.connected = connected; F.paired = paired
            row = self.row(); self.assertTrue(row['forgettable'])
            plan = self.plan(row); self.assertTrue(plan['original']); self.assertTrue(plan['observed'])
            self.assertFalse(plan['requested']); self.assertEqual(plan['connectedDevices'], int(connected)); self.assertEqual(F.calls, [])
            result = self.apply(row, plan)
            self.assertEqual(result['status'], 'applied'); self.assertFalse(result['observed'])
            self.assertEqual(F.calls, [['remove']])
            self.apply(row, plan, code=3); self.assertEqual(F.calls, [['remove']])
    def test_radio_off_blocked_or_unknown_identity_does_not_remove(self):
        for patch in [{'powered': False}, {'power_state': 'on-disabling'}, {'power_state': 'off-blocked'},
                      {'adapter_address': ''}, {'missing': {'Adapter'}}, {'missing': {'AddressType'}}, {'duplicate': True}]:
            F.reset()
            for key, value in patch.items(): setattr(F, key, value)
            row = self.row(); self.assertFalse(row['forgettable']); self.plan(row, code=3)
            self.assertEqual(F.calls, [])
    def test_wrong_token_and_cross_family_confirmation(self):
        row = self.row(); plan = self.plan(row)
        self.apply(row, dict(plan, confirmation='0'*64), code=4)
        other = self.run_core('control-plan', row['id'], 'trust', '--format', 'json')
        self.apply(row, other, code=4)
        self.assertEqual(F.calls, [])
    def test_stale_revisions_and_removal_before_dispatch(self):
        for key, value in [('trusted', True), ('connected', True), ('address_type', 'random'), ('adapter_address', '11:22:33:44:55:99')]:
            F.reset(); row = self.row(); plan = self.plan(row); setattr(F, key, value)
            self.apply(row, plan, code=4); self.assertEqual(F.calls, [])
        F.reset(); row = self.row(); plan = self.plan(row); F.remove_at = F.reads+2
        self.apply(row, plan, code=4); self.assertEqual(F.calls, [])
        for kind in ['removed', 'added']:
            F.reset(); row = self.row(); plan = self.plan(row)
            F.signal_at = F.reads+2; F.signal_kind = kind
            self.apply(row, plan, code=4); self.assertEqual(F.calls, [])
    def test_reply_and_removal_signal_without_absence_are_not_success(self):
        for mode in ['mismatch', 'signal-only', 'denied', 'early-reply']:
            F.reset(); row = self.row(); plan = self.plan(row); F.mode = mode
            result = self.apply(row, plan, code=1)
            self.assertEqual(result['status'], 'uncertain'); self.assertTrue(result['observed']); self.assertEqual(F.calls, [['remove']])
            if mode == 'early-reply':
                deadline = time.monotonic()+1
                while F.present and time.monotonic() < deadline: time.sleep(.01)
                self.assertFalse(F.present)
    def test_error_after_absence_does_not_hide_uncertainty(self):
        row = self.row(); plan = self.plan(row); F.mode = 'late-error'
        result = self.apply(row, plan, code=1)
        self.assertFalse(result['observed']); self.assertFalse(result['applied'])
    def test_controller_owner_loss_and_reuse_are_unknown_not_absent(self):
        for mode in ['owner-loss', 'owner-restart', 'adapter-loss', 'adapter-replaced', 'radio-off', 'reappear', 'transient-reappear', 'new-path', 'path-reused']:
            with self.subTest(mode=mode):
                F.reset(); row = self.row(); plan = self.plan(row); F.mode = mode
                try:
                    result = self.apply(row, plan, code=1); self.assertIsNone(result['observed'])
                    self.assertEqual(F.calls, [['remove']])
                finally:
                    if mode == 'owner-loss': F.name('org.bluez', True)
    def test_missing_signal_and_foreign_signal_still_require_real_snapshot(self):
        for mode in ['no-signal', 'foreign']:
            F.reset(); row = self.row(); plan = self.plan(row); F.mode = mode
            self.assertFalse(self.apply(row, plan)['observed']); self.assertEqual(F.calls, [['remove']])
    def test_unrelated_interfaces_do_not_prove_or_invalidate_absence(self):
        for mode in ['battery-only', 'battery-then-remove', 'other-device']:
            F.reset(); row = self.row(); plan = self.plan(row); F.mode = mode
            result = self.apply(row, plan, code=1 if mode == 'battery-only' else 0)
            self.assertEqual(result['observed'], mode == 'battery-only'); self.assertEqual(F.calls, [['remove']])
    def test_timeout_does_not_send_disconnect_pair_cancel_or_repeat(self):
        row = self.row(); plan = self.plan(row); F.mode = 'timeout'; start = time.monotonic()
        self.apply(row, plan, code=1)
        self.assertLess(time.monotonic()-start, 14); self.assertEqual(F.calls, [['remove']])
    def test_exact_adapter_only(self):
        F.other_adapter = F.same_address_other = True
        rows = self.run_core('inventory', '--format', 'json')['items']
        target = next(r for r in rows if r['kind'] == 'device' and r['state'] == 'paired')
        other = next(r for r in rows if r['kind'] == 'device' and r['id'] != target['id'])
        plan = self.plan(target); self.apply(target, plan)
        after = self.run_core('inventory', '--format', 'json')['items']
        self.assertIn(other, after); self.assertEqual(F.calls, [['remove']])
    def test_no_provider_and_invalid_cli_never_mutate(self):
        F.name('org.bluez', False)
        try: self.run_core('forget-plan', 'a'*64, '--format', 'json', code=3)
        finally: F.name('org.bluez', True)
        for args in [('forget-apply', 'a'*64), ('forget-plan', '../bad'), ('forget-plan', 'a'*64, '--json'),
                     ('forget-plan', 'a'*64, 'forget'), ('forget-apply', 'a'*64, '--confirm', 'b'*64, '--channel-fd', '3'),
                     ('control-plan', 'a'*64, 'forget')]:
            self.run_core(*args, code=2, text=True)
        self.assertEqual(F.calls, [])
    def test_console_is_locale_neutral_for_all_pinned_locales(self):
        row = self.row()
        for fmt in ['text', 'json']:
            expected = self.run_core('forget-plan', row['id'], '--format', fmt, text=True)
            for locale in json.loads((ROOT/'locales.json').read_text())['locales']:
                self.assertEqual(expected, self.run_core('forget-plan', row['id'], '--format', fmt, text=True, locale=locale['synapseId']))
        self.assertEqual(F.calls, [])

if __name__ == '__main__':
    parser = argparse.ArgumentParser(); parser.add_argument('--core', required=True); parser.add_argument('--public', action='store_true')
    args, rest = parser.parse_known_args(); CORE, PREFIX = str(Path(args.core).resolve()), ['system'] if args.public else []
    F = ForgetFixture()
    try: unittest.main(argv=[__file__, *rest], verbosity=2)
    finally: F.close()
