#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""Device policy model on a fresh synthetic bus; not kernel reject-list proof."""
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
spec = importlib.util.spec_from_file_location('block_forget', ROOT/'test-forget.py')
forget = importlib.util.module_from_spec(spec); spec.loader.exec_module(forget)
Gio, GLib, ADAPTER, DEVICE = forget.Gio, forget.GLib, forget.ADAPTER, forget.DEVICE

class BlockFixture(forget.ForgetFixture):
    def __init__(self):
        super().__init__()
        self.connection.unregister_object(self.registrations.pop(3))
        self.register(DEVICE, '''<interface name="org.bluez.Device1">
          <method name="Connect"/><method name="Disconnect"/>
          <property name="Trusted" type="b" access="readwrite"/>
          <property name="Blocked" type="b" access="readwrite"/>
        </interface>''')
        # Explicit Properties interface allows bounded asynchronous replies/errors.
        self.register(DEVICE, '''<interface name="org.freedesktop.DBus.Properties">
          <method name="Set"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="v" direction="in"/></method>
        </interface>''')
    def reset(self):
        super().reset(); self.other_blocked = False
    def objects(self):
        objects = super().objects()
        for interfaces in objects.values():
            device = interfaces.get('org.bluez.Device1')
            if device and 'Adapter' in device and device['Adapter'].unpack() != ADAPTER: device['Blocked'] = GLib.Variant('b', self.other_blocked)
        return objects
    def setup_block(self, action): self.blocked = action == 'unblock'
    def finish_block(self, requested, invocation):
        if self.mode not in ['mismatch', 'denied', 'denied-after-disconnect']: self.blocked = requested
        if requested and self.mode not in ['keep-connected', 'mismatch', 'denied']: self.connected = False
        if self.mode in ['denied', 'denied-after-disconnect', 'late-error']:
            invocation.return_dbus_error('org.bluez.Error.Failed', 'Synthetic failure')
            return False
        self.alter_after_write()
        if self.mode == 'missing-blocked': self.missing.add('Blocked')
        if self.mode == 'duplicate': self.duplicate = True
        if self.mode == 'reappear': self.removed(); self.added()
        if self.mode == 'foreign-add':
            peer = Gio.DBusConnection.new_for_address_sync(os.environ['DBUS_SESSION_BUS_ADDRESS'],
                Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)
            self.added(peer); peer.flush_sync(None); peer.close_sync(None)
        invocation.return_value(None)
        return False
    def method(self, connection, sender, path, interface, method, params, invocation):
        if interface == 'org.freedesktop.DBus.Properties' and method == 'Set':
            iface, prop, value = params.unpack()
            assert path == DEVICE and iface == 'org.bluez.Device1' and type(value) is bool
            if prop == 'Trusted':
                if self.set(connection, sender, path, iface, prop, GLib.Variant('b', value)): invocation.return_value(None)
                else: invocation.return_dbus_error('org.bluez.Error.Failed', 'Synthetic denial')
                return
            assert prop == 'Blocked'
            self.calls.append(['Blocked', value])
            if self.mode == 'timeout': return
            if self.mode == 'delay':
                self.reply_sources.append(GLib.timeout_add(350, lambda: self.finish_block(value, invocation)))
            else: self.finish_block(value, invocation)
            return
        return super().method(connection, sender, path, interface, method, params, invocation)

class BlockTests(unittest.TestCase):
    def setUp(self): F.reset()
    def run_core(self, *args, code=0, text=False, locale='C.UTF-8'):
        env = dict(os.environ, SYNAPSE_SYSTEM_TEST_BUS=os.environ['DBUS_SESSION_BUS_ADDRESS'], LC_ALL=locale)
        p = subprocess.run([CORE, *PREFIX, 'bluetooth', *args], stdin=subprocess.DEVNULL, capture_output=True, env=env, timeout=30)
        self.assertEqual(p.returncode, code, (p.stdout, p.stderr))
        if text: return p.stdout
        self.assertFalse(p.stderr)
        doc = json.loads(p.stdout)
        schema = 'inventory' if doc['schema'].endswith('inventory/v1') else 'pairing' if '.pair.' in doc['schema'] else 'block' if '.block.' in doc['schema'] else 'forget' if '.forget.' in doc['schema'] else 'control'
        Draft202012Validator(json.loads((ROOT/(schema+'.schema.json')).read_text())).validate(doc)
        self.assertLess(len(p.stdout), 8192)
        for raw in [b'AA:BB:CC', b'11:22:33', b'/org/', b':1.']: self.assertNotIn(raw, p.stdout)
        return doc
    def row(self): return next(r for r in self.run_core('inventory', '--format', 'json')['items'] if r['kind'] == 'device')
    def plan(self, row, action, code=0): return self.run_core('block-plan', row['id'], action, '--format', 'json', code=code)
    def apply(self, row, action, plan, code=0): return self.run_core('block-apply', row['id'], action, '--confirm', plan['confirmation'], '--format', 'json', code=code)
    def test_one_setter_after_fresh_consent_no_implicit_pair_trust_radio(self):
        for action in ['block', 'unblock']:
            F.reset(); F.setup_block(action); F.trusted = F.connected = True
            row = self.row(); self.assertEqual(row['blockControls'], [action]); self.assertEqual(row['blocked'], F.blocked)
            plan = self.plan(row, action); self.assertEqual(F.calls, []); self.assertEqual(plan['connectedDevices'], 1)
            result = self.apply(row, action, plan)
            self.assertEqual(result['status'], 'applied'); self.assertEqual(result['observed'], action == 'block')
            self.assertTrue(F.trusted and F.paired); self.assertEqual(F.calls, [['Blocked', action == 'block']])
            self.apply(row, action, plan, code=4); self.assertEqual(len(F.calls), 1)
    def test_offline_unpaired_and_rfkill_do_not_require_radio_unblock(self):
        for action in ['block', 'unblock']:
            for state in [None, 'off', 'off-blocked']:
                F.reset(); F.setup_block(action); F.powered = F.paired = False; F.power_state = state
                row = self.row(); self.assertEqual(row['blockControls'], [action])
                self.apply(row, action, self.plan(row, action)); self.assertFalse(F.powered or F.paired)
                self.assertEqual(F.calls, [['Blocked', action == 'block']])
    def test_missing_state_identity_or_duplicate_is_unavailable(self):
        for patch in [{'missing': {'Blocked'}}, {'missing': {'Adapter'}}, {'missing': {'AddressType'}}, {'adapter_address': ''}, {'duplicate': True}]:
            F.reset()
            for k,v in patch.items(): setattr(F,k,v)
            row = self.row(); self.assertEqual(row['blockControls'], [])
            plan = self.plan(row, 'block', code=3)
            if 'Blocked' in F.missing: self.assertNotIn('blocked', row); self.assertIsNone(plan['observed'])
            self.assertEqual(F.calls, [])
    def test_blocked_target_cannot_start_pairing_or_connect(self):
        F.blocked = True; F.paired = False
        row = self.row(); self.assertFalse(row['pairable'])
        self.run_core('pair-plan', row['id'], '--format', 'json', code=3)
        result = self.run_core('pair-apply', row['id'], '--confirm', 'a'*64, '--format', 'json', code=3)
        self.assertFalse(result['attempted'])
        self.assertNotIn('connect', row['controls']); self.assertNotIn('trust', row['controls'])
        self.assertEqual(F.calls, [])
    def test_cross_action_and_cross_family_tokens_cannot_mutate(self):
        row = self.row(); plan = self.plan(row, 'block')
        self.apply(row, 'block', dict(plan, confirmation='0'*64), code=4)
        self.apply(row, 'unblock', plan, code=4)
        for args in [('control-plan', row['id'], 'trust'), ('forget-plan', row['id'])]:
            old = self.run_core(*args, '--format', 'json'); self.apply(row, 'block', old, code=4)
        self.assertEqual(F.calls, [])
    def test_stale_state_and_second_snapshot_signals_fail_before_attempt(self):
        for key,value in [('blocked',True),('connected',True),('trusted',True),('paired',False),('address_type','random'),('adapter_address','11:22:33:44:55:99')]:
            F.reset(); row=self.row(); plan=self.plan(row,'block'); setattr(F,key,value)
            self.apply(row,'block',plan,code=4); self.assertEqual(F.calls,[])
        for kind in ['removed','added']:
            F.reset(); row=self.row(); plan=self.plan(row,'block'); F.signal_at=F.reads+2; F.signal_kind=kind
            self.apply(row,'block',plan,code=4); self.assertEqual(F.calls,[])
        F.reset(); row=self.row(); plan=self.plan(row,'block'); F.drift_at=F.reads+2
        self.apply(row,'block',plan,code=4); self.assertEqual(F.calls,[])
    def test_error_after_effects_or_requested_observation_stays_uncertain(self):
        for action in ['block','unblock']:
            for mode in ['denied','denied-after-disconnect','mismatch','late-error']:
                F.reset(); F.setup_block(action); F.connected=True
                row=self.row(); plan=self.plan(row,action); F.mode=mode
                result=self.apply(row,action,plan,code=1)
                self.assertEqual(result['status'],'uncertain'); self.assertFalse(result['applied'])
                self.assertEqual(result['observed'], action=='block' if mode=='late-error' else action=='unblock')
                self.assertEqual(F.calls,[['Blocked',action=='block']])
                if mode=='denied-after-disconnect' and action=='block': self.assertFalse(F.connected)
    def test_blocked_model_does_not_certify_disconnection(self):
        F.connected=True; row=self.row(); plan=self.plan(row,'block'); F.mode='keep-connected'
        self.assertTrue(self.apply(row,'block',plan)['observed']); self.assertTrue(F.connected)
    def test_removal_reappearance_owner_or_identity_loss_is_unknown(self):
        for mode in ['owner-loss','owner-restart','remove','remove-adapter','address','address-type','adapter-address','reappear','duplicate','missing-blocked']:
            with self.subTest(mode=mode):
                F.reset(); row=self.row(); plan=self.plan(row,'block'); F.mode=mode
                try:
                    self.assertIsNone(self.apply(row,'block',plan,code=1)['observed'])
                    self.assertEqual(F.calls,[['Blocked',True]])
                finally:
                    if mode=='owner-loss': F.name('org.bluez',True)
    def test_unrelated_and_foreign_signals_are_not_target_identity_loss(self):
        for mode in ['remove-battery','foreign-remove','foreign-add']:
            F.reset(); row=self.row(); plan=self.plan(row,'block'); F.mode=mode
            self.assertTrue(self.apply(row,'block',plan)['observed']); self.assertEqual(F.calls,[['Blocked',True]])
    def test_same_address_in_another_adapter_stays_unchanged(self):
        F.other_adapter=F.same_address_other=True
        rows=self.run_core('inventory','--format','json')['items']
        target=next(r for r in rows if r['kind']=='device' and r['state']=='paired')
        other=next(r for r in rows if r['kind']=='device' and r['id']!=target['id'])
        self.apply(target,'block',self.plan(target,'block'))
        self.assertIn(other,self.run_core('inventory','--format','json')['items']); self.assertEqual(F.calls,[['Blocked',True]])
    def test_timeout_never_compensates_or_retries(self):
        row=self.row(); plan=self.plan(row,'block'); F.mode='timeout'; start=time.monotonic()
        self.apply(row,'block',plan,code=1); self.assertLess(time.monotonic()-start,14); self.assertEqual(F.calls,[['Blocked',True]])
    def test_absent_provider_wrong_target_and_invalid_cli(self):
        F.name('org.bluez',False)
        try: self.run_core('block-plan','a'*64,'block','--format','json',code=3)
        finally: F.name('org.bluez',True)
        adapter=next(r for r in self.run_core('inventory','--format','json')['items'] if r['kind']=='adapter')
        self.plan(adapter,'block',code=3)
        for args in [('block-apply','a'*64,'block'),('block-plan','/raw','block'),('block-plan','a'*64,'Block'),('block-plan','a'*64,'unblock;sh'),
                     ('block-plan','a'*64,'block','--json'),('control-plan','a'*64,'block'),('block-plan','a'*64,'radio-on'),
                     ('block-apply','a'*64,'block','--confirm','b'*64,'--channel-fd','3')]:
            self.run_core(*args,code=2,text=True)
        self.assertEqual(F.calls,[])
    def test_all_pinned_console_locales_are_identical(self):
        for action in ['block','unblock']:
            F.reset(); F.setup_block(action); row=self.row()
            for fmt in ['text','json']:
                expected=self.run_core('block-plan',row['id'],action,'--format',fmt,text=True)
                for loc in json.loads((ROOT/'locales.json').read_text())['locales']:
                    self.assertEqual(expected,self.run_core('block-plan',row['id'],action,'--format',fmt,text=True,locale=loc['synapseId']))
        self.assertEqual(F.calls,[])

if __name__=='__main__':
    parser=argparse.ArgumentParser(); parser.add_argument('--core',required=True); parser.add_argument('--public',action='store_true')
    args,rest=parser.parse_known_args(); CORE=str(Path(args.core).resolve()); PREFIX=['system'] if args.public else []
    F=BlockFixture()
    try: unittest.main(argv=[__file__,*rest],verbosity=2)
    finally: F.close()
