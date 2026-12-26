#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""Private Wayland wire peer. Never connects to a host display or D-Bus."""
import argparse
import copy
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import threading
import time
import unittest
from jsonschema import Draft202012Validator

ROOT = Path(__file__).resolve().parent
U = lambda n: struct.pack('=I', n)
I = lambda n: struct.pack('=i', n)
def text(s):
    b = s.encode() + b'\0'
    return U(len(b)) + b + b'\0' * (-len(b) % 4)
def event(obj, opcode, data=b''):
    return U(obj) + U(((8+len(data)) << 16) | opcode) + data

class Fixture:
    def __init__(self, mode='normal'):
        self.tmp = tempfile.TemporaryDirectory(prefix='sdo-')
        self.root = Path(self.tmp.name)
        self.path = self.root/'wayland-fixture'
        self.mode = mode
        self.requests = []
        self.errors = []
        self.stop = threading.Event()
        self.server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.server.bind(str(self.path)); self.path.chmod(0o600)
        self.server.listen(8); self.server.settimeout(.1)
        self.thread = threading.Thread(target=self.run, daemon=True); self.thread.start()
    def close(self):
        self.stop.set(); self.thread.join(3)
        assert not self.thread.is_alive()
        self.server.close(); self.tmp.cleanup()
    def __enter__(self): return self
    def __exit__(self, *args): self.close()
    def environment(self):
        env = dict(PATH='/usr/bin', LC_ALL='C.UTF-8', LANG='C.UTF-8',
                   SYNAPSE_SYSTEM_TEST_OUTPUT_ROOT=str(self.root),
                   WAYLAND_DISPLAY='wayland-fixture', XDG_RUNTIME_DIR=str(self.root),
                   SYNAPSE_SYSTEM_TEST_BUS='unix:path=/nonexistent',
                   SYNAPSE_SYSTEM_TEST_RFKILL_ROOT='/nonexistent')
        # Instrumentation/private SDK only, also for strict public-CLI syntax tests.
        for key in ['ASAN_OPTIONS','UBSAN_OPTIONS','LSAN_OPTIONS','LD_LIBRARY_PATH']:
            if key in os.environ: env[key] = os.environ[key]
        return env
    def snapshot(self, manager):
        mode = self.mode
        if mode == 'timeout': return b''
        version = 1 if mode in ['v1','v1-bad'] else 4
        chunks = []
        count = 3 if mode == 'total-limit' else 9 if mode == 'heads-limit' else 0 if mode == 'empty' else 2
        modes_per_head = 65 if mode == 'modes-limit' else 64 if mode in ['full', 'total-limit'] else 3
        for i in range(count):
            h = 0xff000000 + i*(modes_per_head+1)
            add = lambda op, data=b'': chunks.append(event(h, op, data))
            chunks.append(event(manager, 0, U(h)))
            name = 'DP-1' if i == 0 or mode == 'duplicate-name' else 'HDMI-A-'+str(i)
            if mode == 'unsafe-name': name = '../private'
            if mode == 'long-name': name = 'A'*64
            add(0, text(name)); add(1, text('PRIVATE-SERIAL-9876' if mode != 'long-metadata' else 'A'*513))
            add(4, I(0 if mode == 'disabled' and i == 1 else 7))  # protocol: non-zero means enabled
            if mode != 'unknown':
                add(6, I(-1920 if i else 0)+I(0)); add(7, I(8 if mode == 'transform' else 1 if i else 0))
                add(8, I(0 if mode == 'scale' else 384 if i else 320))
            if version >= 2:
                add(10, text('PRIVATE-MAKE')); add(11, text('PRIVATE-MODEL')); add(12, text('PRIVATE-SERIAL-9876'))
            if version >= 4 or mode == 'v1-bad': add(13, U(2 if mode == 'vrr' else i % 2))
            for n in range(modes_per_head):
                m = h + n + 1
                add(3, U(m))
                if mode != 'unknown':
                    chunks.append(event(m, 0, I(0 if mode == 'size' else 1920 if n == 0 else 1280)+I(1080 if n == 0 else 720)))
                    if n != 2: chunks.append(event(m, 1, I(0 if mode == 'refresh' else 59940 if n == 0 else 60000)))
                if n == 0: chunks.append(event(m, 2))
            if mode != 'unknown': add(5, U(0xff000001 if mode == 'foreign-current' and i else h+1))
            if mode == 'finished': add(9)
            if mode == 'mode-finished': chunks.append(event(h+1, 3))
        if mode != 'no-done': chunks.append(event(manager, 1, U(42)))
        if mode == 'dirty': chunks.append(event(0xff000000, 8, I(256)))
        if mode == 'manager-finished': chunks.append(event(manager, 2))
        if mode == 'event-flood': chunks.extend([event(0xff000000, 8, I(256))]*2049)
        return b''.join(chunks)
    def run(self):
        while not self.stop.is_set():
            try: peer, _ = self.server.accept()
            except socket.timeout: continue
            with peer:
                peer.settimeout(.1); buf = b''; registry = None; manager = None
                while not self.stop.is_set():
                    try: data = peer.recv(8192)
                    except socket.timeout: continue
                    except (ConnectionResetError, BrokenPipeError): break
                    if not data: break
                    buf += data
                    try:
                        while len(buf) >= 8:
                            obj, sizeop = struct.unpack('=II', buf[:8]); length, op = sizeop >> 16, sizeop & 65535
                            assert 8 <= length <= 4096 and length % 4 == 0
                            if len(buf) < length: break
                            payload = buf[8:length]; buf = buf[length:]; reply = b''
                            if obj == 1 and op == 1:
                                registry, = struct.unpack('=I', payload)
                                self.requests.append('get_registry')
                                if self.mode != 'absent':
                                    reply = event(registry, 0, U(77)+text('zwlr_output_manager_v1')+U(1 if self.mode in ['v1','v1-bad'] else 4))
                                    if self.mode == 'duplicate-manager': reply += event(registry, 0, U(78)+text('zwlr_output_manager_v1')+U(4))
                                    if self.mode == 'global-flood': reply += b''.join(event(registry, 0, U(100+n)+text('fixture_unused')+U(1)) for n in range(256))
                            elif obj == 1 and op == 0:
                                cb, = struct.unpack('=I', payload); self.requests.append('sync')
                                if self.mode == 'disconnect' and manager is not None: break
                                if self.mode == 'timeout' and manager is not None: continue
                                reply = event(cb, 0, U(9))+event(1, 1, U(cb))
                            elif obj == registry and op == 0:
                                assert payload[8:8+len('zwlr_output_manager_v1')] == b'zwlr_output_manager_v1'
                                manager, = struct.unpack('=I', payload[-4:]); self.requests.append('bind-output-manager')
                                reply = self.snapshot(manager)
                                if self.mode == 'removed-global': reply += event(registry, 1, U(77))
                            else:
                                self.requests.append('FORBIDDEN'); raise AssertionError((obj, op))
                            if reply: peer.sendall(reply)
                        else: continue
                        if self.mode == 'disconnect' and manager is not None: break
                    except (BrokenPipeError, ConnectionResetError): break
                    except BaseException as error: self.errors.append(type(error).__name__); break

class OutputsTests(unittest.TestCase):
    def run_core(self, fixture, args=None, patch=None):
        env = fixture.environment(); env.update(patch or {})
        result = subprocess.run([CORE, *PREFIX, 'display', *(args or ['outputs-inventory','--format','json'])],
            env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=6)
        self.assertLessEqual(len(result.stdout), 131072)
        self.assertEqual(result.stderr, b'', result.stderr)
        self.assertNotIn(b'PRIVATE-', result.stdout)
        self.assertNotIn(str(fixture.root).encode(), result.stdout)
        if args is None:
            doc = json.loads(result.stdout); VALIDATOR.validate(doc)
            self.assertEqual(result.returncode, 0 if doc['available'] else 3)
            return doc
        return result
    def test_read_only_inventory_and_optional_fields(self):
        with Fixture() as f:
            d = self.run_core(f)
            self.assertTrue(d['available']); self.assertEqual(d['protocolVersion'],4)
            self.assertEqual(len(d['items']),2)
            first = d['items'][0]
            self.assertEqual(first['label'],'DP-1'); self.assertTrue(first['enabled'])
            self.assertEqual(first['scale256'],320)
            self.assertEqual(first['modes'][0]['refreshMilliHz'],59940)
            self.assertIsNone(first['modes'][2]['refreshMilliHz'])
            self.assertEqual(first['currentModeId'], first['modes'][0]['id'])
            self.assertFalse(first['adaptiveSync'])
            self.assertEqual(f.requests,['get_registry','sync','bind-output-manager','sync']); self.assertFalse(f.errors)
    def test_disabled_has_no_active_geometry_but_keeps_modes(self):
        with Fixture('disabled') as f:
            row = self.run_core(f)['items'][1]; self.assertFalse(row['enabled']); self.assertEqual(len(row['modes']),3)
            for k in ['currentModeId','x','y','scale256','transform','adaptiveSync']: self.assertIsNone(row[k])
    def test_v1_unknown_vrr_and_missing_fields_are_not_zero(self):
        with Fixture('v1') as f:
            d=self.run_core(f);self.assertEqual(d['protocolVersion'],1);self.assertIsNone(d['items'][0]['adaptiveSync'])
        with Fixture('v1-bad') as f:
            self.assertEqual(self.run_core(f)['reason'],'protocol-error')
        with Fixture('unknown') as f:
            row=self.run_core(f)['items'][0]
            for k in ['currentModeId','x','y','scale256','transform']: self.assertIsNone(row[k])
            self.assertIsNone(row['modes'][0]['width']); self.assertIsNone(row['modes'][0]['height'])
    def test_absent_duplicate_empty_and_incomplete_provider(self):
        for mode, reason in [('absent','unsupported-provider'),('empty','no-devices'),('duplicate-manager','unsupported-provider'),
                             ('no-done','state-conflict'),('dirty','state-conflict')]:
            with self.subTest(mode=mode), Fixture(mode) as f:
                d=self.run_core(f);self.assertFalse(d['available']);self.assertEqual(d['reason'],reason)
    def test_invalid_numeric_values_and_foreign_current(self):
        for mode in ['scale','transform','size','refresh','vrr','foreign-current']:
            with self.subTest(mode=mode), Fixture(mode) as f:
                d=self.run_core(f);self.assertFalse(d['available']);self.assertEqual(d['reason'],'protocol-error')
    def test_identity_duplicate_unsafe_and_bounds(self):
        for mode, reason in [('duplicate-name','identity-unavailable'),('unsafe-name','identity-unavailable'),('long-name','identity-unavailable'),
                             ('long-metadata','limit-exceeded'),('heads-limit','limit-exceeded'),('modes-limit','limit-exceeded')]:
            with self.subTest(mode=mode), Fixture(mode) as f: self.assertEqual(self.run_core(f)['reason'],reason)
    def test_hotplug_and_global_loss_never_publish_partial_state(self):
        for mode in ['finished','mode-finished','removed-global','manager-finished']:
            with self.subTest(mode=mode), Fixture(mode) as f:
                d=self.run_core(f); self.assertEqual(d['reason'],'state-conflict'); self.assertEqual(d['items'],[])
    def test_time_and_disconnect_are_bounded(self):
        for mode in ['timeout','disconnect']:
            with self.subTest(mode=mode), Fixture(mode) as f:
                started=time.monotonic();d=self.run_core(f)
                self.assertLess(time.monotonic()-started,4)
                self.assertEqual(d['reason'],'timeout' if mode=='timeout' else 'backend-error')
    def test_no_default_no_host_fallback_and_unsafe_session(self):
        with Fixture() as f:
            for patch in [{'SYNAPSE_SYSTEM_TEST_OUTPUT_ROOT':''},{'WAYLAND_DISPLAY':''},{'WAYLAND_DISPLAY':'../escape'},
                          {'WAYLAND_DISPLAY':str(f.path)},{'XDG_RUNTIME_DIR':'/nonexistent'},{'WAYLAND_SOCKET':'3'}]:
                with self.subTest(patch=patch):
                    d=self.run_core(f,patch=patch);self.assertFalse(d['available'])
            self.assertEqual(f.requests,[])
    def test_directory_and_socket_must_be_private_owned_and_not_symlinks(self):
        with Fixture() as f:
            f.root.chmod(0o755);self.assertEqual(self.run_core(f)['reason'],'access-denied');f.root.chmod(0o700)
            original=f.root/'original';f.path.rename(original);f.path.symlink_to(original)
            self.assertEqual(self.run_core(f)['reason'],'access-denied');f.path.unlink();original.rename(f.path)
            f.path.chmod(0o666);self.assertEqual(self.run_core(f)['reason'],'access-denied')
            self.assertEqual(f.requests,[])
    def test_exact_mode_limit_total_limit_and_event_floods(self):
        with Fixture('full') as f:
            d=self.run_core(f);self.assertTrue(d['available']);self.assertEqual(sum(len(h['modes']) for h in d['items']),128)
        for mode in ['total-limit','event-flood','global-flood']:
            with self.subTest(mode=mode),Fixture(mode) as f:self.assertEqual(self.run_core(f)['reason'],'limit-exceeded')
    def test_cli_debug_environment_cannot_log_provider_metadata(self):
        with Fixture() as f:self.assertTrue(self.run_core(f,patch={'WAYLAND_DEBUG':'1'})['available'])
    def test_cli_rejects_mutating_and_arbitrary_options(self):
        with Fixture() as f:
            for args in [['outputs-plan','a'*64],['outputs-apply','a'*64,'--confirm','b'*64],['outputs-inventory','--json'],
                         ['outputs-inventory','--format','yaml'],['outputs-inventory','--socket',str(f.path)],
                         ['outputs-inventory','--confirm','a'*64],['outputs-inventory','--format','json','--format','json']]:
                env=f.environment()
                r=subprocess.run([CORE,*PREFIX,'display',*args],env=env,capture_output=True,timeout=3)
                self.assertEqual(r.returncode,2);self.assertEqual(r.stdout,b'')
            self.assertEqual(f.requests,[])
    def test_all_64_locales_text_json_deterministic_and_no_metadata_leak(self):
        with Fixture() as f:
            base=self.run_core(f)
            expected=None
            for locale in sorted((ROOT/'i18n').glob('*.ts')):
                self.assertEqual(self.run_core(f,patch={'LC_ALL':locale.stem,'LANG':locale.stem}),base)
                r=self.run_core(f,['outputs-inventory','--format','text'],{'LC_ALL':locale.stem,'LANG':locale.stem})
                self.assertEqual(r.returncode,0)
                if expected is None: expected=r.stdout
                self.assertEqual(r.stdout,expected)
                self.assertIn(b'Read-only compositor snapshot',r.stdout)
            self.assertNotIn('FORBIDDEN',f.requests);self.assertFalse(f.errors)

if __name__ == '__main__':
    parser=argparse.ArgumentParser();parser.add_argument('--core',required=True);parser.add_argument('--public',action='store_true')
    options,remaining=parser.parse_known_args();CORE=str(Path(options.core).resolve());PREFIX=['system'] if options.public else []
    VALIDATOR=Draft202012Validator(json.loads((ROOT/'outputs.schema.json').read_text()))
    unittest.main(argv=['test-outputs',*remaining],verbosity=2)
