#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Optional cross-project C/C fixture gate. Run only in a hardware-free sandbox."""
import argparse
from contextlib import contextmanager
import ctypes
import json
import os
from pathlib import Path
import resource
import selectors
import signal
import stat
import subprocess
import tempfile
import time

from jsonschema import Draft202012Validator

ROOT = Path(__file__).resolve().parents[1]
LIMIT = 65536
LIBC = ctypes.CDLL(None, use_errno=True)


def spawn(argv, environment, output):
    parent = os.getpid()
    def prepare():
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
        if LIBC.prctl(1, signal.SIGKILL, 0, 0, 0) or os.getppid() != parent:
            os._exit(126)
    return subprocess.Popen(argv, env=environment, stdin=subprocess.DEVNULL,
                            stdout=output, stderr=output, start_new_session=True,
                            preexec_fn=prepare)


def ended(child):
    return os.waitid(os.P_PID, child.pid, os.WEXITED | os.WNOHANG | os.WNOWAIT)


def reap(child):
    # No poll()/wait() before group cleanup: preserve the owned leader identity.
    ended(child)
    assert os.getpgid(child.pid) == child.pid
    os.killpg(child.pid, signal.SIGKILL)
    child.wait(timeout=2)


def execute(argv, environment):
    child = spawn(argv, environment, subprocess.PIPE)
    data = bytearray()
    deadline = time.monotonic() + 16
    try:
        with selectors.DefaultSelector() as selector:
            os.set_blocking(child.stdout.fileno(), False)
            selector.register(child.stdout, selectors.EVENT_READ)
            observation = None
            while selector.get_map() or observation is None:
                observation = ended(child)
                assert time.monotonic() < deadline, 'native fixture deadline'
                for key, _ in selector.select(0.01):
                    block = os.read(key.fd, 4096)
                    if block:
                        data.extend(block)
                        assert len(data) <= LIMIT, 'native fixture output bound'
                    else:
                        selector.unregister(key.fileobj)
            assert observation.si_code == os.CLD_EXITED, 'native fixture signaled'
            return observation.si_status, bytes(data)
    finally:
        reap(child)
        child.stdout.close()


@contextmanager
def provider(fixture, mode, locale, library):
    with tempfile.TemporaryDirectory(prefix='sg-', dir='/tmp') as temporary:
        base = Path(temporary)
        for name in ('h', 'r', 'c', 's'):
            (base / name).mkdir(mode=0o700)
        environment = {'PATH': '/usr/bin:/bin', 'HOME': str(base/'h'),
                       'XDG_RUNTIME_DIR': str(base/'r'), 'XDG_CONFIG_HOME': str(base/'c'),
                       'XDG_STATE_HOME': str(base/'s'), 'LANG': locale, 'LC_ALL': locale,
                       'TZ': 'UTC', 'SYNAPSE_GOXLR': str(fixture),
                       'LD_LIBRARY_PATH': str(library)}
        socket = base/'r/synapse/goxlr-provider.sock'
        if mode == 'absent':
            yield environment
            assert not socket.exists(), 'consumer activated the provider'
            return
        child = spawn([str(fixture), 'provider-serve-fixture', '--clients', '64', '--mode', mode],
                      environment, subprocess.DEVNULL)
        try:
            deadline = time.monotonic() + 3
            while not socket.exists():
                assert ended(child) is None and time.monotonic() < deadline, 'provider readiness'
                time.sleep(0.005)  # Read-only readiness, never retry a mutation.
            metadata = socket.lstat()
            assert stat.S_ISSOCK(metadata.st_mode) and metadata.st_mode & 0o777 == 0o600
            yield environment
        finally:
            reap(child)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--settings-fixture', type=Path, required=True)
    parser.add_argument('--goxlr-fixture', type=Path, required=True)
    parser.add_argument('--core-library', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    assert not args.output.exists(), 'refuse evidence overwrite'
    for path, name in [(args.settings_fixture, 'synapse-settings-test'),
                       (args.goxlr_fixture, 'synapse-goxlr-fixture')]:
        assert path.is_absolute() and path.name == name and not path.is_symlink()
        metadata = path.stat()
        assert stat.S_ISREG(metadata.st_mode) and not metadata.st_mode & 0o022
        assert 0 < metadata.st_size < 16 * 1024 * 1024 and os.access(path, os.X_OK)
    assert b'SYNAPSE_GOXLR_TEST_USB_FIXTURE' in args.goxlr_fixture.read_bytes()
    validators = {kind: Draft202012Validator(json.loads((ROOT/'schemas'/name).read_bytes()))
                  for kind, name in [('status', 'audio-goxlr-status-v2.schema.json'),
                                     ('plan', 'audio-goxlr-control-plan-v1.schema.json'),
                                     ('receipt', 'audio-goxlr-control-receipt-v1.schema.json')]}
    rows = []
    def command(environment, arguments, kind, expected=0):
        code, raw = execute([str(args.settings_fixture), 'audio', *arguments, '--format', 'json'], environment)
        assert code == expected, (arguments[0], code, raw[:512])
        document = json.loads(raw)
        validators[kind].validate(document)
        assert document['hardwareReadback'] is False
        assert document['hardwareExactRollback'] is False
        return document

    for mode in ('normal', 'full-model', 'profile-setup-eligible',
                 'partial-capability', 'cough-hold', 'generation-saturated-microphone', 'absent'):
        with provider(args.goxlr_fixture, mode, 'it_IT.UTF-8', args.core_library) as env:
            status = command(env, ['goxlr-status'], 'status')
            assert status['status'] == ('Inactive' if mode == 'absent' else 'Ready')
            assert status['providerActive'] == (mode != 'absent')
            if mode in ('absent', 'profile-setup-eligible', 'generation-saturated-microphone'):
                assert status['mutationAvailable'] is False
            if mode == 'cough-hold':
                assert status['devices'][0]['cough']['available'] is False
            rows.append({'mode': mode, 'operation': 'status', 'passed': True})

    controls = [f'fader-{fader}-{kind}' for kind in ('volume', 'mute') for fader in 'abcd']
    controls += ['cough-mute', 'headphones-volume', 'line-out-volume']
    for mode, locale in [('normal', 'en_US.UTF-8'), ('full-model', 'it_IT.UTF-8')]:
        for control in controls:
            requested = 1 if control.endswith('mute') else 95
            with provider(args.goxlr_fixture, mode, locale, args.core_library) as env:
                plan = command(env, ['plan-goxlr-control', '--control', control, '--value', str(requested)], 'plan')
                assert plan['requestedValue'] == requested
                result = command(env, ['set-goxlr-control', '--control', control, '--value', str(requested),
                                      '--original', str(plan['originalValue']), '--cohort', plan['cohort'],
                                      '--ack', 'synapse-settings/audio-goxlr-popup/v1'], 'receipt')
                assert result['status'] in ('Applied', 'AlreadyApplied') and result['observedValue'] == requested
                status = command(env, ['goxlr-status'], 'status')
                assert status['status'] == 'Ready'
                device = status['devices'][0]
                if control.startswith('fader-'):
                    value = device['faders']['abcd'.index(control[6])]['muted' if control.endswith('mute') else 'volume']
                elif control == 'cough-mute':
                    value = device['cough']['muted']
                else:
                    value = device['outputs']['headphonesVolume' if control == 'headphones-volume' else 'lineOutVolume']
                assert value == requested
                rows.append({'mode': mode, 'control': control, 'operation': 'plan-apply-readback', 'passed': True})
    receipt = {'schema': 'synapse.settings.goxlr.native-fixture-integration/v1',
               'cases': rows, 'productionHardwareUsed': False, 'providerAutostartObserved': False,
               'physicalAudioQualified': False, 'scope': 'compiled private provider fixture and Settings C CLI; no Qt or live device claim'}
    with args.output.open('x') as output:
        output.write(json.dumps(receipt, indent=2)+'\n')
    print(f'native GoXLR/Settings contract: PASS cases={len(rows)} controls=11 models=2 private-fixtures-only')


if __name__ == '__main__':
    main()
