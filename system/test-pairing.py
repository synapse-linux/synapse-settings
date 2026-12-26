#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""C pairing against a synthetic BlueZ, private fresh bus and anonymous secret channel."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import select
import socket
import signal
import termios
import struct
import subprocess
import time
import unittest
from jsonschema import Draft202012Validator
import gi
gi.require_version('Gio', '2.0')
from gi.repository import Gio, GLib

spec = importlib.util.spec_from_file_location('core_fixture', Path(__file__).with_name('test-core.py'))
base = importlib.util.module_from_spec(spec)
spec.loader.exec_module(base)
ADAPTER = base.ADAPTER
DEVICE = ADAPTER + '/dev_AA_BB_CC_DD_EE_77'
OTHER = ADAPTER + '/dev_AA_BB_CC_DD_EE_88'
AGENT = '/org/synapse/Settings/Pairing'
DEFAULT = ':fixture.existing-default'
PIN = b'SyntheticPin7'
KEY = b'470291'
ROOT = Path(__file__).resolve().parent
PAIR_SCHEMA = Draft202012Validator(json.loads((ROOT / 'pairing.schema.json').read_text()))
PROMPT_SCHEMA = Draft202012Validator(json.loads((ROOT / 'prompt.schema.json').read_text()))

class PairFixture(base.Fixture):
    def __init__(self):
        super().__init__()
        self.register('/org/bluez', '''<interface name="org.bluez.AgentManager1">
          <method name="RegisterAgent"><arg type="o" direction="in"/><arg type="s" direction="in"/></method>
          <method name="UnregisterAgent"><arg type="o" direction="in"/></method>
          <method name="RequestDefaultAgent"><arg type="o" direction="in"/></method>
        </interface>''')
        self.register(DEVICE, '''<interface name="org.bluez.Device1">
          <method name="Pair"/><method name="CancelPairing"/><method name="Connect"/>
        </interface>''')
        self.foreign = Gio.DBusConnection.new_for_address_sync(os.environ['DBUS_SESSION_BUS_ADDRESS'],
            Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)

    def reset(self):
        super().reset()
        self.paired = False
        self.present = True
        self.address_type = 'public'
        self.mode = 'pin'
        self.agents = {DEFAULT: '/existing/default'}
        self.pending_pair = None
        self.pair_sender = None
        self.replies = []
        self.prompts_sent = 0
        self.foreign_denied = 0
        self.display_delay_ms = 0

    def finish_pair(self, success):
        invocation, self.pending_pair = self.pending_pair, None
        if invocation:
            if success:
                self.paired = not self.mismatch
                invocation.return_value(None)
            else:
                invocation.return_dbus_error('org.bluez.Error.AuthenticationRejected', 'Synthetic pairing failure')

    def request(self, method, signature, values, callback=None, foreign=False):
        self.prompts_sent += 1
        connection = self.foreign if foreign else self.connection
        def received(connection, result):
            good = False
            try:
                reply = connection.call_finish(result).unpack()
                good = (reply == (PIN.decode(),)) if method == 'RequestPinCode' else (reply == (int(KEY),)) if method == 'RequestPasskey' else reply == ()
            except GLib.Error:
                pass
            self.replies.append(good)
            if callback:
                callback(good)
            elif method.startswith('Display') and self.display_delay_ms:
                GLib.timeout_add(self.display_delay_ms, lambda: (self.finish_pair(good), False)[1])
            else:
                self.finish_pair(good)
        connection.call(self.pair_sender, AGENT, 'org.bluez.Agent1', method,
            GLib.Variant(signature, values), None, Gio.DBusCallFlags.NO_AUTO_START, 6000, None, received)

    def name_changed(self, connection, sender, path, interface, signal_name, params):
        super().name_changed(connection, sender, path, interface, signal_name, params)
        name, old, new = params.unpack()
        if not new:
            self.agents.pop(name, None)
            if name == self.pair_sender:
                self.finish_pair(False)

    def method(self, connection, sender, path, interface, method, params, invocation):
        if method == 'GetManagedObjects':
            objects = {ADAPTER: {'org.bluez.Adapter1': {
                'Alias': GLib.Variant('s', 'Fixture adapter'), 'Powered': GLib.Variant('b', self.powered),
                'Discovering': GLib.Variant('b', False)}}}
            if self.present:
                objects[DEVICE] = {'org.bluez.Device1': {
                    'Alias': GLib.Variant('s', 'Fixture keyboard'), 'Address': GLib.Variant('s', 'AA:BB:CC:DD:EE:77'),
                    'Adapter': GLib.Variant('o', ADAPTER), 'AddressType': GLib.Variant('s', self.address_type),
                    'Paired': GLib.Variant('b', self.paired), 'Connected': GLib.Variant('b', False)}}
            invocation.return_value(GLib.Variant('(a{oa{sa{sv}}})', (objects,)))
        elif method == 'RegisterAgent':
            agent, capability = params.unpack()
            assert agent == AGENT and capability == 'KeyboardDisplay' and sender not in self.agents
            self.calls.append(['register'])
            self.agents[sender] = agent
            invocation.return_value(None)
        elif method == 'UnregisterAgent':
            assert params.unpack() == (AGENT,)
            self.calls.append(['unregister'])
            self.agents.pop(sender, None)
            invocation.return_value(None)
        elif method == 'Pair':
            assert sender in self.agents and path == DEVICE and self.pending_pair is None
            self.calls.append(['pair'])
            self.pending_pair = invocation
            self.pair_sender = sender
            mode = self.mode
            if mode == 'pin': self.request('RequestPinCode', '(o)', (DEVICE,))
            elif mode == 'passkey': self.request('RequestPasskey', '(o)', (DEVICE,))
            elif mode == 'confirmation': self.request('RequestConfirmation', '(ou)', (DEVICE, int(KEY)))
            elif mode == 'display-pin': self.request('DisplayPinCode', '(os)', (DEVICE, PIN.decode()))
            elif mode == 'display-passkey':
                def progress(good):
                    if not good: self.finish_pair(False)
                    else: self.request('DisplayPasskey', '(ouq)', (DEVICE, int(KEY), 6))
                self.request('DisplayPasskey', '(ouq)', (DEVICE, int(KEY), 2), progress)
            elif mode == 'authorization': self.request('RequestAuthorization', '(o)', (DEVICE,))
            elif mode == 'service': self.request('AuthorizeService', '(os)', (DEVICE, 'fixture-service'))
            elif mode == 'foreign':
                def denied(good):
                    if good: self.finish_pair(False); return
                    self.foreign_denied += 1
                    if self.foreign_denied == 1: self.request('RequestPinCode', '(o)', (DEVICE,), denied, foreign=True)
                    else: self.request('RequestPinCode', '(o)', (DEVICE,))
                self.request('RequestPinCode', '(o)', (OTHER,), denied)
            elif mode == 'release':
                self.agents.pop(sender)
                self.request('Release', '()', (), lambda _: None)
            elif mode == 'remove':
                self.present = False
                self.connection.emit_signal(None, '/', 'org.freedesktop.DBus.ObjectManager', 'InterfacesRemoved',
                    GLib.Variant('(oas)', (DEVICE, ['org.bluez.Device1'])))
            elif mode == 'owner-loss': self.name('org.bluez', False)
            elif mode == 'early-success':
                self.request('RequestPinCode', '(o)', (DEVICE,), lambda _: None)
                GLib.timeout_add(40, lambda: (self.finish_pair(True), False)[1])
            elif mode == 'cancel-prompt':
                self.request('RequestPinCode', '(o)', (DEVICE,), lambda _: None)
                GLib.timeout_add(40, lambda: (self.request('Cancel', '()', (), lambda _: None), False)[1])
            elif mode == 'silent': pass
            else: raise AssertionError(mode)
        elif method in ('Connect', 'CancelPairing', 'RequestDefaultAgent'):
            self.calls.append(['FORBIDDEN', method])
            invocation.return_dbus_error('org.bluez.Error.Rejected', 'Unexpected mutation')
        else:
            super().method(connection, sender, path, interface, method, params, invocation)

    def close(self):
        self.foreign.close_sync(None)
        super().close()

def frame(op, seq, data=b''):
    return struct.pack('!4sBBIH', b'SBP1', op, 0, seq, len(data)) + data

class PairTests(unittest.TestCase):
    def setUp(self):
        F.name('org.bluez', True)
        F.reset()
        self.env = dict(os.environ, SYNAPSE_SYSTEM_TEST_BUS=os.environ['DBUS_SESSION_BUS_ADDRESS'], SYNAPSE_SYSTEM_TEST_PAIR_MS='1200', LC_ALL='C.UTF-8')

    def plain(self, *args, expected=0, schema=PAIR_SCHEMA):
        p = subprocess.run([CORE, *PREFIX, 'bluetooth', *args, '--format', 'json'], env=self.env,
            stdin=subprocess.DEVNULL, capture_output=True, start_new_session=True, timeout=5)
        self.assertEqual(p.returncode, expected, 'unexpected CLI exit')
        self.assertFalse(p.stderr, 'unexpected diagnostic')
        value = json.loads(p.stdout)
        if schema: schema.validate(value)
        return value

    def plan(self):
        inv = self.plain('inventory', schema=None)
        row = next(i for i in inv['items'] if i['kind'] == 'device')
        self.assertTrue(row['pairable'])
        return self.plain('pair-plan', row['id'])

    def run_pair(self, mode='pin', response='accept', expected=0, plan=None):
        F.mode = mode
        plan = plan or self.plan()
        local, remote = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        remote_fd = remote.fileno()
        if response == 'pre-cancel': local.send(frame(18, 0))
        args = [CORE, *PREFIX, 'bluetooth', 'pair-apply', plan['id'], '--confirm', plan['confirmation'], '--channel-fd', '3', '--format', 'json']
        p = subprocess.Popen(['/usr/bin/python3', '-I', str(ROOT / 'pairing-test-fd.py'), str(remote_fd), *args],
            env=self.env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            pass_fds=(remote_fd,), start_new_session=True)
        remote.close()
        metadata = []
        kind = 'none'
        end = time.monotonic() + 6
        closed = False
        try:
            while p.poll() is None and time.monotonic() < end:
                if closed: time.sleep(.01); continue
                if not select.select([local], [], [], .1)[0]: continue
                packet = local.recv(1025)
                if not packet: closed = True; continue
                magic, op, reserved, seq, n = struct.unpack('!4sBBIH', packet[:12])
                self.assertTrue(magic == b'SBP1' and reserved == 0 and n == len(packet)-12)
                data = packet[12:]
                if op == 1:
                    doc = json.loads(data); PROMPT_SCHEMA.validate(doc); metadata.append(doc)
                    kind = doc['kind']
                else:
                    self.assertEqual(op, 2)
                    self.assertTrue(data == (PIN if kind == 'display-pin' else KEY), 'private code mismatch')
                answer = kind in ('pin', 'passkey') and op == 1 or kind == 'confirmation' and op == 2
                if answer:
                    if response == 'accept': local.send(frame(16, seq, PIN if kind == 'pin' else KEY if kind == 'passkey' else b''))
                    elif response == 'reject': local.send(frame(17, seq))
                    elif response == 'cancel': local.send(frame(18, 0))
                    elif response == 'stale': local.send(frame(16, seq+1, PIN))
                    elif response == 'invalid': local.send(frame(16, seq, b'\0'))
                    elif response == 'malformed': local.send(b'bad')
                    elif response == 'oversized': local.send(frame(16, seq, b'x'*1100))
                    elif response == 'disconnect': local.close(); closed = True
                    elif response != 'wait': raise AssertionError(response)
            if p.poll() is None: self.fail('pairing process exceeded fixture deadline')
            out, err = p.communicate(timeout=1)
            self.assertEqual(p.returncode, expected, 'unexpected pairing exit')
            self.assertFalse(err, 'unexpected diagnostic')
            for secret in (PIN, KEY):
                self.assertNotIn(secret, out + err)
                self.assertNotIn(secret.decode(), repr(args) + repr(self.env) + json.dumps(metadata))
            result = json.loads(out); PAIR_SCHEMA.validate(result)
            self.assertNotIn('/org/', out.decode()); self.assertNotIn('AA:BB', out.decode())
            self.assertFalse(any(c[0] == 'FORBIDDEN' for c in F.calls))
            end = time.monotonic() + 1
            while len(F.agents) != 1 and time.monotonic() < end: time.sleep(.01)
            self.assertEqual(F.agents, {DEFAULT: '/existing/default'})
            return result, metadata
        finally:
            if p.poll() is None: p.kill(); p.wait(timeout=2)
            local.close()

    def test_plan_has_no_agent_or_pair_side_effects(self):
        self.assertEqual(self.plan()['status'], 'planned')
        self.assertEqual(F.calls, [])

    def test_pair_plan_is_locale_neutral(self):
        plan = self.plan()
        for locale in json.loads((ROOT / 'locales.json').read_text())['locales']:
            self.env['LC_ALL'] = locale['synapseId']
            self.assertEqual(self.plain('pair-plan', plan['id']), plan)
        self.assertEqual(F.calls, [])

    def test_pin_and_passkey(self):
        for mode in ('pin', 'passkey', 'confirmation', 'display-pin', 'display-passkey'):
            with self.subTest(mode=mode):
                F.reset()
                result, prompts = self.run_pair(mode)
                self.assertEqual(result['status'], 'paired')
                self.assertTrue(result['pairedObserved'])
                self.assertEqual(F.calls, [['register'], ['pair'], ['unregister']])
                if mode == 'display-passkey': self.assertEqual([p['entered'] for p in prompts if p['kind'] == mode], [2, 6])

    def test_rejection_cancellation_and_invalid_frames_do_not_retry(self):
        for answer in ('reject', 'cancel', 'stale', 'invalid', 'malformed', 'oversized', 'disconnect', 'wait'):
            with self.subTest(answer=answer):
                F.reset()
                result, _ = self.run_pair(response=answer, expected=1)
                self.assertEqual(result['status'], 'uncertain')
                self.assertEqual(F.calls.count(['pair']), 1)
                self.assertFalse(result['pairedObserved'])

    def test_prequeued_cancel_never_pairs(self):
        result, _ = self.run_pair(response='pre-cancel', expected=3)
        self.assertFalse(result['attempted'])
        self.assertEqual(F.calls, [])

    def test_wrong_token_no_registration(self):
        plan = self.plan(); plan['confirmation'] = '0'*64
        result, _ = self.run_pair(plan=plan, expected=4)
        self.assertEqual(result['status'], 'conflict'); self.assertEqual(F.calls, [])

    def test_identity_change_invalidates_plan(self):
        plan = self.plan(); F.powered = False
        result, _ = self.run_pair(plan=plan, expected=3)
        self.assertFalse(result['attempted']); self.assertEqual(F.calls, [])

    def test_address_type_is_bound_to_confirmation(self):
        plan = self.plan(); F.address_type = 'random'
        result, _ = self.run_pair(plan=plan, expected=4)
        self.assertEqual(result['status'], 'conflict'); self.assertEqual(F.calls, [])

    def test_no_channel_no_agent(self):
        plan = self.plan()
        result = self.plain('pair-apply', plan['id'], '--confirm', plan['confirmation'], expected=3)
        self.assertEqual(result['reason'], 'channel-unavailable'); self.assertEqual(F.calls, [])

    def test_non_seqpacket_descriptor_is_rejected_before_registration(self):
        plan = self.plan()
        for kind in ('file', 'stream'):
            with self.subTest(kind=kind):
                sockets = socket.socketpair() if kind == 'stream' else None
                fd = sockets[1].fileno() if sockets else os.open('/dev/null', os.O_RDWR)
                try:
                    args = [CORE, *PREFIX, 'bluetooth', 'pair-apply', plan['id'], '--confirm', plan['confirmation'], '--channel-fd', '3', '--format', 'json']
                    p = subprocess.run(['/usr/bin/python3', '-I', str(ROOT / 'pairing-test-fd.py'), str(fd), *args],
                        pass_fds=(fd,), env=self.env, capture_output=True, stdin=subprocess.DEVNULL, timeout=5)
                    self.assertEqual(p.returncode, 3); self.assertFalse(p.stderr)
                    result = json.loads(p.stdout); PAIR_SCHEMA.validate(result)
                    self.assertEqual(result['reason'], 'channel-unavailable'); self.assertEqual(F.calls, [])
                finally:
                    if sockets:
                        for s in sockets: s.close()
                    else: os.close(fd)

    def test_foreground_tty_keeps_pin_out_of_json_and_restores_echo(self):
        for cancel in (False, True):
            with self.subTest(cancel=cancel):
                F.reset(); plan = self.plan()
                master, slave = os.openpty()
                initial = termios.tcgetattr(slave)
                args = [CORE, *PREFIX, 'bluetooth', 'pair-apply', plan['id'], '--confirm', plan['confirmation'], '--format', 'json']
                p = subprocess.Popen(['/usr/bin/python3', '-I', str(ROOT / 'pairing-test-tty.py'), os.ttyname(slave), *args],
                    stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=self.env, start_new_session=True)
                try:
                    terminal = b''; deadline = time.monotonic() + 4
                    while b'Enter device PIN' not in terminal and time.monotonic() < deadline:
                        if select.select([master], [], [], .1)[0]: terminal += os.read(master, 1024)
                    self.assertIn(b'Enter device PIN', terminal)
                    self.assertFalse(termios.tcgetattr(slave)[3] & termios.ECHO)
                    if cancel: p.send_signal(signal.SIGTERM)
                    else: os.write(master, PIN + b'\n')
                    out, err = p.communicate(timeout=4)
                    self.assertEqual(p.returncode, 1 if cancel else 0)
                    self.assertFalse(err)
                    self.assertNotIn(PIN, out + err + terminal)
                    result = json.loads(out); PAIR_SCHEMA.validate(result)
                    self.assertEqual(result['status'], 'uncertain' if cancel else 'paired')
                    self.assertEqual(termios.tcgetattr(slave), initial)
                finally:
                    if p.poll() is None: p.kill(); p.wait(timeout=2)
                    os.close(master); os.close(slave)

    def test_foreign_sender_and_device_are_refused(self):
        result, _ = self.run_pair('foreign')
        self.assertEqual(result['status'], 'paired'); self.assertEqual(F.foreign_denied, 2)

    def test_services_and_incoming_authorization_are_never_approved(self):
        for mode in ('authorization', 'service'):
            F.reset(); self.run_pair(mode, expected=1)
            self.assertEqual(F.replies, [False])

    def test_release_hotplug_owner_loss_cancel_and_early_success(self):
        for mode in ('release', 'remove', 'owner-loss', 'cancel-prompt', 'early-success', 'silent'):
            with self.subTest(mode=mode):
                F.name('org.bluez', True); F.reset()
                result, _ = self.run_pair(mode, response='wait', expected=1)
                self.assertEqual(result['status'], 'uncertain')
                self.assertEqual(F.calls.count(['pair']), 1)
                if mode in ('owner-loss', 'remove'): self.assertNotIn(['cancel'], F.calls)

    def test_reply_without_paired_readback_is_uncertain(self):
        F.mismatch = True
        result, _ = self.run_pair(expected=1)
        self.assertFalse(result['pairedObserved'])

    def test_already_paired_and_radio_off_are_not_pairable(self):
        for paired, powered in ((True, True), (False, False)):
            F.paired, F.powered = paired, powered
            inv = self.plain('inventory', schema=None)
            row = next(i for i in inv['items'] if i['kind'] == 'device')
            self.assertFalse(row['pairable'])
            self.assertEqual(self.plain('pair-plan', row['id'], expected=3)['status'], 'unavailable')
        self.assertEqual(F.calls, [])

if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--core', required=True)
    parser.add_argument('--primary', action='store_true')
    args, remaining = parser.parse_known_args()
    CORE, PREFIX = str(Path(args.core).resolve()), ['system'] if args.primary else []
    F = PairFixture()
    try: unittest.main(argv=[__file__, *remaining], verbosity=2)
    finally: F.close()
