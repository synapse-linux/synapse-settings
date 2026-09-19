#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Private rfkill ABI model. Never opens a real rfkill device or sysfs tree."""
import argparse
import collections
import errno
import json
import os
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import tempfile
import threading
import time
import unittest

ROOT = Path(__file__).resolve().parent
CORE = None
PREFIX = []

def event(index=3, kind=2, op=0, soft=1, hard=0, reasons=0, extended=True):
    return struct.pack('=IBBBB', index, kind, op, soft, hard) + (bytes([reasons]) if extended else b'')

class Fixture:
    def __init__(self, mode='normal'):
        self.root = Path(tempfile.mkdtemp(prefix='srf-')); self.mode = mode
        self.lock = threading.RLock(); self.clients = []; self.threads = []; self.writes = []; self.opens = []
        self.errors = []; self.nodes = {}; self.closed = False; self.changed = False
        (self.root/'sys/class/rfkill').mkdir(parents=True)
        (self.root/'device').touch(mode=0o600)
        (self.root/'boot_id').write_text('12345678-1234-1234-1234-123456789abc\n')
        self.add(3, 2, 1, 0); self.add(7, 1, 1, 0); self.add(9, 2, 0, 0)
        self.server = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.server.bind(str(self.root/'io')); self.server.listen(12); self.server.settimeout(.1)
        self.thread = threading.Thread(target=self.accept, daemon=True); self.thread.start()
    def add(self, index, kind, soft, hard, reasons=0):
        self.nodes[index] = [kind, soft, hard, reasons]
        d = self.root/f'sys/devices/platform/fixture/rfkill/rfkill{index}'; d.mkdir(parents=True, exist_ok=True)
        for k, v in {'index':str(index), 'type':'bluetooth' if kind == 2 else 'wlan', 'name':f'Fixture switch {index}'}.items():
            (d/k).write_text(v+'\n')
        link = self.root/f'sys/class/rfkill/rfkill{index}'
        if not link.is_symlink(): link.symlink_to(f'../../devices/platform/fixture/rfkill/rfkill{index}')
    def packet(self, idx, op=0):
        kind, soft, hard, reasons = self.nodes[idx]
        return event(idx, kind, op, soft, hard, reasons, self.mode != 'v1')
    def broadcast(self, packet):
        for _, queue in self.clients: queue.append(packet)
    def change(self, idx, soft=None, hard=None, reasons=None):
        with self.lock:
            if soft is not None: self.nodes[idx][1] = soft
            if hard is not None: self.nodes[idx][2] = hard
            if reasons is not None: self.nodes[idx][3] = reasons
            self.broadcast(self.packet(idx, 2))
    def replace(self, idx):
        self.broadcast(self.packet(idx, 1))
        d = self.root/f'sys/devices/platform/fixture/rfkill/rfkill{idx}'
        d.rename(d.with_name(d.name + '-old'))
        kind, soft, hard, reasons = self.nodes[idx]
        self.add(idx, kind, soft, hard, reasons); self.broadcast(self.packet(idx, 0))
    def accept(self):
        while not self.closed:
            try: peer, _ = self.server.accept()
            except TimeoutError: continue
            except OSError: break
            thread = threading.Thread(target=self.serve, args=(peer,), daemon=True)
            self.threads.append(thread); thread.start()
    def serve(self, peer):
        queue = collections.deque(); entry = (peer, queue); writable = False; empties = 0
        try:
            peer.settimeout(4)
            request = peer.recv(16)
            assert request in (b'I0', b'I1'), request
            writable = request == b'I1'
            with self.lock:
                self.opens.append(writable)
                if self.mode == 'denied' or (self.mode == 'write-denied' and writable):
                    peer.send(b'D'); return
                queue.extend(self.packet(i) for i in sorted(self.nodes))
                if self.mode == 'malformed': queue.append(b'bad')
                if self.mode == 'duplicate': queue.append(self.packet(3))
                if self.mode == 'oversized': queue.append(event()+b'extra')
                if self.mode == 'bad-bool': queue.append(event(op=2,soft=2))
                if self.mode == 'bad-op': queue.append(event(op=3))
                if self.mode == 'orphan': queue.append(event(index=999,op=2))
                self.clients.append(entry)
                peer.send(b'8' if self.mode == 'v1' else b'9')
            while not self.closed:
                data = peer.recv(64)
                if not data: break
                with self.lock:
                    if data == b'R':
                        if not queue:
                            empties += 1
                            if writable and empties == 2 and not self.changed:
                                self.changed = True
                                if self.mode == 'pre-drift':
                                    self.change(3,soft=0); self.change(3,soft=1)
                                if self.mode == 'pre-replace': self.replace(3)
                                if self.mode == 'foreign': self.change(7,soft=0)
                            if self.mode == 'flood': queue.append(self.packet(7,2))
                        peer.send(queue.popleft() if queue else b'E')
                    elif data.startswith(b'W'):
                        assert writable and len(data) == 9, data
                        self.writes.append(list(struct.unpack('=IBBBB', data[1:])))
                        idx, kind, op, soft, hard = self.writes[-1]
                        assert [idx,kind,op,soft,hard] == [3,2,2,0,0], self.writes
                        if self.mode not in ('ignored', 'write-error', 'short-write', 'timeout'):
                            self.change(3,soft=0)
                        if self.mode == 'hard-after': self.change(3,hard=1,reasons=1)
                        if self.mode == 'reappear': self.replace(3)
                        if self.mode == 'remove':
                            self.broadcast(self.packet(3,1)); del self.nodes[3]
                        if self.mode == 'malformed-after': self.broadcast(b'bad')
                        if self.mode == 'close-after': return
                        if self.mode == 'timeout': time.sleep(1.4)
                        result = -errno.EIO if self.mode in ('write-error','late-error') else 4 if self.mode == 'short-write' else 8
                        peer.send(struct.pack('=i', result))
                    else: raise AssertionError(data)
        except (BrokenPipeError, ConnectionResetError, TimeoutError): pass
        except Exception as e: self.errors.append(repr(e))
        finally:
            with self.lock:
                if entry in self.clients: self.clients.remove(entry)
            peer.close()
    def call(self, *args, locale='C', text=False):
        env = dict(os.environ, SYNAPSE_SYSTEM_TEST_RFKILL_ROOT=str(self.root), SYNAPSE_SYSTEM_TEST_BUS='unix:path=/nonexistent',
                   DBUS_SESSION_BUS_ADDRESS='unix:path=/nonexistent', DBUS_SYSTEM_BUS_ADDRESS='unix:path=/nonexistent', LC_ALL=locale)
        p = subprocess.run([str(CORE), *PREFIX, 'bluetooth', *args, '--format', 'text' if text else 'json'], env=env,
                           capture_output=True, timeout=15)
        assert not p.stderr, p.stderr
        assert len(p.stdout) < 32768
        return p.returncode, p.stdout.decode() if text else json.loads(p.stdout)
    def inventory(self):
        code, doc = self.call('rfkill-inventory'); assert code == 0, doc
        return doc
    def target(self): return self.inventory()['items'][0]['id']
    def plan(self):
        target = self.target(); code, doc = self.call('rfkill-plan',target); assert code == 0, doc
        return target, doc['confirmation']
    def apply(self, target, ack): return self.call('rfkill-apply',target,'--confirm',ack)
    def close(self):
        self.closed = True; self.server.close(); self.thread.join(2)
        for t in self.threads: t.join(2)
        shutil.rmtree(self.root)
        assert not self.errors, self.errors
    def __enter__(self): return self
    def __exit__(self,*args): self.close()

class RfkillTests(unittest.TestCase):
    def validate(self, name, doc):
        from jsonschema import Draft202012Validator
        Draft202012Validator(json.loads((ROOT/name).read_text())).validate(doc)
    def test_inventory_separates_types_soft_hard_and_is_read_only(self):
        with Fixture() as f:
            for soft, hard, mask, reason in [(0,0,0,'none'),(1,0,0,'none'),(0,1,1,'signal'),(1,1,2,'not-owner'),(1,1,3,'signal-and-not-owner'),(1,1,4,'unknown')]:
                f.nodes[3] = [2,soft,hard,mask]
                doc=f.inventory(); self.validate('rfkill-inventory.schema.json',doc)
                row=doc['items'][0]; self.assertEqual((row['softBlocked'],row['hardBlocked'],row['hardBlockReason']),(bool(soft),bool(hard),reason))
                self.assertEqual(row['unblockAvailable'],bool(soft and not hard)); self.assertEqual(len(doc['items']),2)
            self.assertEqual(f.writes,[]); self.assertNotIn(True,f.opens)
    def test_plan_and_one_typed_unblock_with_fresh_readback(self):
        with Fixture() as f:
            target,ack=f.plan(); self.assertEqual(f.writes,[]); self.assertNotIn(True,f.opens)
            code,doc=f.apply(target,ack); self.validate('rfkill.schema.json',doc)
            self.assertEqual((code,doc['status'],doc['softBlocked'],doc['hardBlocked']),(0,'applied',False,False))
            self.assertEqual(f.writes,[[3,2,2,0,0]]); self.assertEqual(f.nodes[7],[1,1,0,0]); self.assertEqual(f.nodes[9],[2,0,0,0])
    def test_v1_has_unknown_hardware_reason_without_guessing(self):
        with Fixture('v1') as f:
            f.nodes[3]=[2,1,1,1]; row=f.inventory()['items'][0]
            self.assertEqual(row['hardBlockReason'],'unknown'); self.assertFalse(row['unblockAvailable'])
            f.nodes[3]=[2,1,0,0]; target,ack=f.plan(); self.assertEqual(f.apply(target,ack)[0],0)
    def test_permissions_no_hardware_override_and_no_implicit_power(self):
        with Fixture() as f:
            target=f.target()
            for soft,hard in [(1,1),(0,1),(0,0)]:
                f.nodes[3]=[2,soft,hard,1 if hard else 0]
                code,doc=f.call('rfkill-plan',target); self.assertEqual(code,3); self.assertEqual(doc['confirmation'],'')
            f.nodes[3]=[2,1,0,0]; (f.root/'device').chmod(0o400)
            row=f.inventory()['items'][0]; self.assertFalse(row['unblockAvailable']); self.assertEqual(row['reason'],'not-writable')
            self.assertEqual(f.writes,[])
    def test_access_denied_apply_does_not_attempt_write(self):
        with Fixture() as f:
            target,ack=f.plan(); f.mode='write-denied'; code,doc=f.apply(target,ack)
            self.assertEqual((code,doc['attempted']),(3,False)); self.assertEqual(f.writes,[])
        with Fixture('denied') as f:
            code,doc=f.call('rfkill-inventory'); self.assertEqual((code,doc['reason'],doc['items']),(3,'access-denied',[]))
    def test_wrong_stale_cross_family_and_foreign_ids(self):
        with Fixture() as f:
            target,ack=f.plan()
            for t,a in [(target,'a'*64),('a'*64,ack),(target,'b'*64)]:
                code,doc=f.apply(t,a); self.assertEqual(code,4); self.assertFalse(doc['attempted'])
            f.nodes[3][1]=0; code,doc=f.apply(target,ack); self.assertIn(code,(3,4)); self.assertFalse(doc['attempted'])
            self.assertEqual(f.writes,[])
    def test_identity_boot_device_and_metadata_drift_reject_tokens(self):
        for mode in ['boot','device','name','node','type','index']:
            with self.subTest(mode=mode), Fixture() as f:
                target,ack=f.plan(); d=f.root/'sys/devices/platform/fixture/rfkill/rfkill3'
                if mode=='boot': (f.root/'boot_id').write_text('abcdefab-1234-1234-1234-123456789abc\n')
                elif mode=='device': (f.root/'device').rename(f.root/'old-device'); (f.root/'device').touch(mode=0o600)
                elif mode=='node': f.replace(3)
                else: (d/mode).write_text({'name':'changed\n','type':'wlan\n','index':'9\n'}[mode])
                code,doc=f.apply(target,ack); self.assertIn(code,(3,4)); self.assertFalse(doc['attempted']); self.assertEqual(f.writes,[])
    def test_intermediate_change_and_remove_readd_before_dispatch(self):
        for mode in ['pre-drift','pre-replace']:
            with self.subTest(mode=mode), Fixture() as f:
                target,ack=f.plan(); f.mode=mode; code,doc=f.apply(target,ack)
                self.assertEqual((code,doc['status'],doc['attempted']),(4,'conflict',False)); self.assertEqual(f.writes,[])
    def test_unrelated_event_does_not_target_other_radio(self):
        with Fixture() as f:
            target,ack=f.plan(); f.mode='foreign'; self.assertEqual(f.apply(target,ack)[0],0)
            self.assertEqual(f.writes,[[3,2,2,0,0]])
    def test_write_errors_ignored_short_timeout_and_error_after_effects_are_uncertain(self):
        for mode in ['write-error','late-error','ignored','short-write','timeout','close-after']:
            with self.subTest(mode=mode), Fixture() as f:
                target,ack=f.plan(); f.mode=mode; code,doc=f.apply(target,ack); self.validate('rfkill.schema.json',doc)
                self.assertEqual((code,doc['status'],doc['attempted'],doc['applied']),(1,'uncertain',True,False))
                self.assertEqual(len(f.writes),1)
    def test_after_write_loss_hard_block_or_protocol_error_never_claims_success(self):
        for mode in ['remove','reappear','hard-after','malformed-after']:
            with self.subTest(mode=mode), Fixture() as f:
                target,ack=f.plan(); f.mode=mode; code,doc=f.apply(target,ack)
                self.assertEqual((code,doc['status'],doc['applied']),(1,'uncertain',False)); self.assertEqual(len(f.writes),1)
    def test_malformed_duplicate_oversized_boolean_operation_orphan_and_flood(self):
        for mode in ['malformed','duplicate','oversized','bad-bool','bad-op','orphan','flood']:
            with self.subTest(mode=mode), Fixture(mode) as f:
                code,doc=f.call('rfkill-inventory'); self.assertEqual(code,3); self.assertEqual(doc['items'],[]); self.assertEqual(f.writes,[])
    def test_no_devices_and_bounded_inventory(self):
        with Fixture() as f:
            f.nodes={7:[1,1,0,0]}; code,doc=f.call('rfkill-inventory'); self.assertEqual((code,doc['reason']),(3,'no-devices'))
            for i in range(33): f.add(100+i,2,1,0)
            code,doc=f.call('rfkill-inventory'); self.assertEqual((code,doc['reason']),(3,'limit-exceeded'))
    def test_sysfs_traversal_symlinks_bad_metadata_and_unsafe_labels(self):
        for mode in ['escape','attribute-link','oversized','nul','index','directory']:
            with self.subTest(mode=mode), Fixture() as f:
                d=f.root/'sys/devices/platform/fixture/rfkill/rfkill3'
                if mode=='escape':
                    p=f.root/'sys/class/rfkill/rfkill3'; p.unlink(); p.symlink_to('/tmp')
                elif mode=='attribute-link': (d/'type').unlink(); (d/'type').symlink_to(d/'index')
                elif mode=='directory': (d/'index').unlink(); (d/'index').mkdir()
                else: (d/('index' if mode=='index' else 'name')).write_bytes({'oversized':b'x'*4096,'nul':b'name\x00bad\n','index':b'03\n'}[mode])
                code,doc=f.call('rfkill-inventory'); self.assertEqual(code,3); self.assertEqual(f.writes,[])
        with Fixture() as f:
            (f.root/'sys/devices/platform/fixture/rfkill/rfkill3/name').write_text('AA:BB:CC:DD:EE:FF\n')
            self.assertNotIn('AA:BB',json.dumps(f.inventory()))
    def test_unknown_capability_does_not_fall_back_to_live_and_cli_is_strict(self):
        env=dict(os.environ,SYNAPSE_SYSTEM_TEST_RFKILL_ROOT='/nonexistent',SYNAPSE_SYSTEM_TEST_BUS='unix:path=/nonexistent')
        p=subprocess.run([str(CORE),*PREFIX,'bluetooth','rfkill-inventory','--format','json'],env=env,capture_output=True,timeout=3)
        self.assertEqual(p.returncode,3); self.assertEqual(json.loads(p.stdout)['reason'],'provider-unavailable')
        for args in [['bluetooth','rfkill-inventory','--json'],['bluetooth','rfkill-apply','a'*64],['bluetooth','rfkill-plan','/sys/foo'],
                     ['bluetooth','rfkill-plan','a'*64,'unblock'],['power','rfkill-inventory'],['bluetooth','rfkill-inventory','--channel-fd','3'],
                     ['bluetooth','rfkill-apply','a'*64,'--confirm','b'*64,'--cancel-fd','3']]:
            p=subprocess.run([str(CORE),*PREFIX,*args],env=env,capture_output=True,timeout=3); self.assertEqual(p.returncode,2,args)
    def test_text_and_json_are_locale_neutral(self):
        with Fixture() as f:
            target,ack=f.plan()
            text=f.call('rfkill-plan',target,text=True)[1]; machine=f.call('rfkill-plan',target)[1]
            for path in sorted((ROOT/'i18n').glob('*.ts')):
                self.assertEqual(f.call('rfkill-plan',target,locale=path.stem,text=True)[1],text)
                self.assertEqual(f.call('rfkill-plan',target,locale=path.stem)[1],machine)
            self.assertIn('hardware',text.lower()); self.assertEqual(f.writes,[])

if __name__ == '__main__':
    parser=argparse.ArgumentParser(); parser.add_argument('--core',type=Path,required=True); parser.add_argument('--public',action='store_true')
    args,rest=parser.parse_known_args(); CORE=args.core.resolve(); PREFIX=['system'] if args.public else []
    unittest.main(argv=[__file__,*rest],verbosity=2)
