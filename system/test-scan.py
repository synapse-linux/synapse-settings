#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""Caller-scoped discovery on a private synthetic bus; no RF/real BlueZ proof."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import tempfile
import time
import unittest
from jsonschema import Draft202012Validator

ROOT = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('scan_control', ROOT/'test-controls.py')
control = importlib.util.module_from_spec(spec); spec.loader.exec_module(control)
Gio, GLib, ADAPTER = control.Gio, control.GLib, control.ADAPTER
CANCEL = b'{"schema":"synapse.settings.bluetooth.scan.cancel/v1"}'

class ScanFixture(control.ControlFixture):
    def __init__(self):
        super().__init__()
        self.subscription = self.connection.signal_subscribe('org.freedesktop.DBus', 'org.freedesktop.DBus', 'NameOwnerChanged',
            '/org/freedesktop/DBus', None, Gio.DBusSignalFlags.NONE, self.owner_gone)
    def reset(self):
        super().reset(); self.sessions = set(); self.senders = []; self.signal_at = 0; self.signal_kind = 'removed'; self.started_marker = None
    def owner_gone(self, connection, sender, path, interface, name, params):
        who, old, new = params.unpack()
        if not new: self.sessions.discard(who)
    def objects(self):
        objects = super().objects()
        objects[ADAPTER]['org.bluez.Adapter1']['Discovering'] = GLib.Variant('b', bool(self.sessions))
        return objects
    def adapter_signal(self, connection=None, added=False):
        connection = connection or self.connection
        connection.emit_signal(None, '/', 'org.freedesktop.DBus.ObjectManager', 'InterfacesAdded' if added else 'InterfacesRemoved',
            GLib.Variant('(oa{sa{sv}})', (ADAPTER, {'org.bluez.Adapter1': {}})) if added else GLib.Variant('(oas)', (ADAPTER, ['org.bluez.Adapter1'])))
    def method(self, connection, sender, path, interface, method, params, invocation):
        if method == 'GetManagedObjects' and self.reads + 1 == self.signal_at:
            self.adapter_signal(added=self.signal_kind == 'added')
        if method not in ['StartDiscovery', 'StopDiscovery']: return super().method(connection, sender, path, interface, method, params, invocation)
        assert path == ADAPTER and params.unpack() == ()
        start = method == 'StartDiscovery'; self.calls.append(['start' if start else 'stop']); self.senders.append(sender)
        if start:
            if self.started_marker: self.started_marker.write_text('started\n')
            assert sender not in self.sessions
            if self.mode != 'start-denied': self.sessions.add(sender)
            if self.mode in ['owner-loss', 'owner-restart', 'remove-adapter', 'adapter-address']: self.alter_after_write()
            if self.mode == 'reappear': self.adapter_signal(); self.adapter_signal(added=True)
            if self.mode == 'foreign-signal':
                peer = self.peer(); self.adapter_signal(peer); peer.flush_sync(None); peer.close_sync(None)
            if self.mode in ['start-timeout', 'start-delay']:
                self.reply_sources.append(GLib.timeout_add(1400 if self.mode == 'start-timeout' else 400, lambda: (invocation.return_value(None), False)[1])); return
        else:
            assert sender in self.sessions, 'Stop is caller-scoped, never a new sender'
            if self.mode != 'stop-denied': self.sessions.remove(sender)
            if self.mode == 'stop-timeout': return
        if self.mode == ('start-denied' if start else 'stop-denied') or (not start and self.mode == 'stop-late-error'):
            invocation.return_dbus_error('org.bluez.Error.Failed', 'Synthetic failure')
        else: invocation.return_value(None)
    def peer(self):
        return Gio.DBusConnection.new_for_address_sync(os.environ['DBUS_SESSION_BUS_ADDRESS'],
            Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)
    def other_start(self):
        peer = self.peer()
        peer.call_sync('org.bluez', ADAPTER, 'org.bluez.Adapter1', 'StartDiscovery', None, None, Gio.DBusCallFlags.NO_AUTO_START, 1000, None)
        self.calls.clear(); self.senders.clear(); return peer
    def close(self):
        self.connection.signal_unsubscribe(self.subscription); super().close()

class ScanTests(unittest.TestCase):
    def setUp(self): F.reset()
    def env(self): return dict(os.environ, SYNAPSE_SYSTEM_TEST_BUS=os.environ['DBUS_SESSION_BUS_ADDRESS'])
    def decode(self, p, code):
        self.assertEqual(p.returncode, code, (p.stdout, p.stderr)); self.assertFalse(p.stderr)
        self.assertLess(len(p.stdout), 8192)
        for raw in [b'/org/', b':1.', b'11:22:33', b'AA:BB:CC']: self.assertNotIn(raw, p.stdout)
        doc=json.loads(p.stdout); kind='inventory' if '.inventory/' in doc['schema'] else 'scan'
        Draft202012Validator(json.loads((ROOT/(kind+'.schema.json')).read_text())).validate(doc); return doc
    def run_core(self, *args, code=0):
        return self.decode(subprocess.run([CORE,*PREFIX,'bluetooth',*args,'--format','json'], stdin=subprocess.DEVNULL, capture_output=True, env=self.env(), timeout=30),code)
    def row(self): return next(r for r in self.run_core('inventory')['items'] if r['kind']=='adapter')
    def plan(self, row, code=0): return self.run_core('scan-plan', row['id'], code=code)
    def apply(self, row, plan, code=0, cancel=None, mode=None):
        if mode: F.mode=mode
        argv=[CORE,*PREFIX,'bluetooth','scan-apply',row['id'],'--confirm',plan['confirmation'],'--format','json']
        a=b=None
        if cancel is not None:
            a,b=socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET|socket.SOCK_NONBLOCK)
            argv=['/usr/bin/python3','-B',str(ROOT/'pairing-test-fd.py'),str(b.fileno()),*argv,'--cancel-fd','3']
            if cancel in ['queued','bad','oversized','empty','duplicate']:
                a.send(CANCEL if cancel in ['queued','duplicate'] else b'' if cancel=='empty' else b'{}' if cancel=='bad' else b'x'*65)
                if cancel=='duplicate': a.send(CANCEL)
        p=subprocess.Popen(argv,stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,stderr=subprocess.PIPE,env=self.env(),pass_fds=(() if b is None else (b.fileno(),)))
        if b: b.close()
        try:
            if cancel in ['during','eof','signal','bad-during']:
                end=time.monotonic()+3
                while not F.calls and p.poll() is None and time.monotonic()<end: time.sleep(.01)
                self.assertEqual(F.calls,[['start']])
                if cancel=='eof': a.close(); a=None
                elif cancel=='signal': p.send_signal(signal.SIGINT)
                else: a.send(CANCEL if cancel=='during' else b'{}')
            stdout,stderr=p.communicate(timeout=30)
            return self.decode(subprocess.CompletedProcess(argv,p.returncode,stdout,stderr),code)
        finally:
            if a: a.close()
            if p.poll() is None: p.kill(); p.wait()
            p.stdout.close(); p.stderr.close()
    def test_plan_read_only_and_complete_releases_only_own_session(self):
        other=F.other_start()
        try:
            row=self.row(); self.assertTrue(row['scanAvailable']); self.assertTrue(row['discovering'])
            plan=self.plan(row); self.assertEqual(F.calls,[])
            result=self.apply(row,plan); self.assertEqual(result['status'],'complete'); self.assertTrue(result['sessionReleased'])
            self.assertTrue(result['discovering']); self.assertEqual(F.calls,[['start'],['stop']]); self.assertEqual(F.senders[0],F.senders[1])
            self.assertEqual(F.sessions,{other.get_unique_name()})
        finally: other.close_sync(None)
    def test_cancel_queued_never_starts(self):
        for cancel in ['queued','empty','duplicate']:
            F.reset(); row=self.row(); result=self.apply(row,self.plan(row),cancel=cancel)
            self.assertEqual(result['status'],'cancelled'); self.assertFalse(result['attempted']); self.assertEqual(F.calls,[])
    def test_cancel_during_start_wait_and_eof_release_once(self):
        for cancel in ['during','eof','signal']:
            F.reset(); row=self.row(); start=time.monotonic()
            result=self.apply(row,self.plan(row),cancel=cancel,mode='start-delay')
            self.assertEqual(result['status'],'cancelled'); self.assertTrue(result['sessionReleased']); self.assertLess(time.monotonic()-start,3)
            self.assertEqual(F.calls,[['start'],['stop']])
    def test_plain_headless_sigterm_without_descriptor(self):
        row=self.row(); plan=self.plan(row)
        p=subprocess.Popen([CORE,*PREFIX,'bluetooth','scan-apply',row['id'],'--confirm',plan['confirmation'],'--format','json'],env=self.env(),stdout=subprocess.PIPE,stderr=subprocess.PIPE,stdin=subprocess.DEVNULL)
        try:
            end=time.monotonic()+3
            while not F.calls and time.monotonic()<end: time.sleep(.01)
            self.assertEqual(F.calls,[['start']]); p.send_signal(signal.SIGTERM)
            stdout,stderr=p.communicate(timeout=5)
            self.assertEqual(self.decode(subprocess.CompletedProcess([],p.returncode,stdout,stderr),0)['status'],'cancelled')
        finally:
            if p.poll() is None: p.kill(); p.wait()
    def test_bad_frames_pre_and_post_dispatch_do_not_claim_cancelled(self):
        for cancel in ['bad','oversized','bad-during']:
            F.reset(); row=self.row(); result=self.apply(row,self.plan(row),cancel=cancel,code=1 if cancel=='bad-during' else 3)
            self.assertEqual(result['status'],'uncertain' if cancel=='bad-during' else 'unavailable')
            self.assertEqual(F.calls,[['start'],['stop']] if cancel=='bad-during' else [])
    def test_start_error_or_timeout_never_sends_stop_from_unproven_session(self):
        for mode in ['start-denied','start-timeout']:
            F.reset(); row=self.row(); result=self.apply(row,self.plan(row),mode=mode,code=1)
            self.assertEqual(result['status'],'uncertain'); self.assertFalse(result['started']); self.assertEqual(F.calls,[['start']])
    def test_stop_error_even_global_false_stays_uncertain(self):
        for mode in ['stop-denied','stop-timeout','stop-late-error']:
            F.reset(); row=self.row(); result=self.apply(row,self.plan(row),mode=mode,cancel='during',code=1)
            self.assertFalse(result['sessionReleased']); self.assertEqual(result['status'],'uncertain'); self.assertEqual(F.calls,[['start'],['stop']])
            if mode!='stop-denied': self.assertFalse(result['discovering'])
    def test_controller_owner_loss_or_reappearance_does_not_stop_replacement(self):
        for mode in ['owner-loss','owner-restart','remove-adapter','adapter-address','reappear']:
            F.reset(); row=self.row()
            try:
                result=self.apply(row,self.plan(row),mode=mode,code=1)
                self.assertEqual(result['status'],'uncertain'); self.assertIsNone(result['discovering']); self.assertEqual(F.calls,[['start']])
            finally:
                if mode=='owner-loss': F.name('org.bluez',True)
    def test_foreign_signal_and_other_client_survive_cancel(self):
        other=F.other_start()
        try:
            row=self.row(); result=self.apply(row,self.plan(row),mode='foreign-signal',cancel='during')
            self.assertEqual(result['status'],'cancelled'); self.assertTrue(result['discovering']); self.assertEqual(F.sessions,{other.get_unique_name()})
        finally: other.close_sync(None)
    def test_tokens_stale_state_and_watch_before_start(self):
        row=self.row(); plan=self.plan(row)
        self.apply(row,dict(plan,confirmation='0'*64),code=4)
        legacy=subprocess.run([CORE,*PREFIX,'bluetooth','plan',row['id'],'1','--format','json'],env=self.env(),capture_output=True,timeout=5)
        self.apply(row,json.loads(legacy.stdout),code=4)
        for kind in ['removed','added']:
            F.reset(); row=self.row(); plan=self.plan(row); F.signal_at=F.reads+2; F.signal_kind=kind
            self.apply(row,plan,code=4); self.assertEqual(F.calls,[])
        F.reset(); row=self.row(); plan=self.plan(row); F.trusted=True
        self.apply(row,plan,code=4); self.assertEqual(F.calls,[])
    def test_radio_off_unstable_or_missing_identity_are_unavailable(self):
        for attr,value in [('powered',False),('power_state','on-disabling'),('power_state','off-blocked'),('adapter_address','')]:
            F.reset(); setattr(F,attr,value); row=self.row(); self.assertFalse(row['scanAvailable']); self.plan(row,code=3); self.assertEqual(F.calls,[])
    def test_no_provider_invalid_descriptor_and_cli(self):
        F.name('org.bluez',False)
        try: self.run_core('scan-plan','a'*64,code=3)
        finally: F.name('org.bluez',True)
        row=self.row(); plan=self.plan(row)
        self.run_core('scan-apply',row['id'],'--confirm',plan['confirmation'],'--cancel-fd','3',code=3)
        for args in [('scan-plan','/raw'),('scan-plan','a'*64,'--json'),('scan-plan','a'*64,'--cancel-fd','3'),('scan-apply','a'*64),
                     ('scan-apply','a'*64,'--confirm','b'*64,'--cancel-fd','4'),('control-plan','a'*64,'scan')]:
            p=subprocess.run([CORE,*PREFIX,'bluetooth',*args],env=self.env(),capture_output=True,timeout=5); self.assertEqual(p.returncode,2)
        self.assertEqual(F.calls,[])
    def test_channel_rejects_wrong_type_named_endpoints_file_and_wrong_parent(self):
        row=self.row(); plan=self.plan(row)
        argv=[CORE,*PREFIX,'bluetooth','scan-apply',row['id'],'--confirm',plan['confirmation'],'--cancel-fd','3','--format','json']
        def reject(fd, nested=False):
            command=['/usr/bin/python3','-B',str(ROOT/'pairing-test-fd.py'),str(fd),*argv]
            if nested:
                code='import os,subprocess,sys; os.dup2(int(sys.argv[1]),3); sys.exit(subprocess.call(sys.argv[2:],pass_fds=(3,)))'
                command=['/usr/bin/python3','-c',code,str(fd),*argv]
            p=subprocess.run(command,pass_fds=(fd,),stdin=subprocess.DEVNULL,capture_output=True,env=self.env(),timeout=5)
            self.assertEqual(self.decode(p,3)['reason'],'channel-unavailable')
        for kind,nonblock,nested in [(socket.SOCK_STREAM,True,False),(socket.SOCK_SEQPACKET,False,False),(socket.SOCK_SEQPACKET,True,True)]:
            a,b=socket.socketpair(socket.AF_UNIX,kind)
            try: b.setblocking(not nonblock); reject(b.fileno(),nested)
            finally: a.close(); b.close()
        with (ROOT/'scan.schema.json').open('rb') as f: reject(f.fileno())
        with tempfile.TemporaryDirectory(prefix='scan-fd-') as temporary:
            listener=socket.socket(socket.AF_UNIX,socket.SOCK_SEQPACKET); listener.bind(temporary+'/socket'); listener.listen(1)
            client=socket.socket(socket.AF_UNIX,socket.SOCK_SEQPACKET); client.connect(temporary+'/socket'); server,_=listener.accept()
            try:
                for peer in [client,server]: peer.setblocking(False); reject(peer.fileno())
            finally: server.close(); client.close(); listener.close()
        self.assertEqual(F.calls,[])
    def test_console_locale_neutral(self):
        row=self.row(); expected={}
        locales=json.loads((ROOT/'locales.json').read_text())['locales']
        for locale in locales:
            loc=locale['synapseId']
            for fmt in ['text','json']:
                env=dict(self.env(),LC_ALL=loc+'.UTF-8',LANG=loc+'.UTF-8')
                p=subprocess.run([CORE,*PREFIX,'bluetooth','scan-plan',row['id'],'--format',fmt],env=env,capture_output=True,timeout=5)
                self.assertEqual(p.returncode,0); self.assertEqual(p.stdout,expected.setdefault(fmt,p.stdout))

if __name__=='__main__':
    parser=argparse.ArgumentParser(); parser.add_argument('--core',required=True); parser.add_argument('--public',action='store_true')
    args,rest=parser.parse_known_args(); CORE=str(Path(args.core).resolve()); PREFIX=['system'] if args.public else []
    F=ScanFixture()
    try: unittest.main(argv=['test-scan',*rest],verbosity=2)
    finally: F.close()
