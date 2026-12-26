#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""QML -> typed adapter -> test fd wrapper -> public C dispatcher -> C helper -> private synthetic BlueZ."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

spec = importlib.util.spec_from_file_location('pair_fixture', Path(__file__).with_name('test-pairing.py'))
pair = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pair)

def digest(path):
    data = path.read_bytes()
    assert len(data) < 32*1024*1024
    return hashlib.sha256(data).hexdigest()

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--core', type=Path, required=True)
    parser.add_argument('--gui', type=Path, required=True)
    parser.add_argument('--library-path', type=Path, required=True)
    parser.add_argument('--output-root', type=Path, required=True)
    parser.add_argument('--locales', nargs='+', default=['en_US', 'it_IT', 'ar'])
    args = parser.parse_args()
    core, gui, library = args.core.resolve(), args.gui.resolve(), args.library_path.resolve()
    assert core.is_file() and gui.is_file() and library.is_dir()
    args.output_root.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix='run-', dir=args.output_root.resolve()))
    runtime = output / 'runtime'; runtime.mkdir(mode=0o700)
    home = output / 'home'; home.mkdir(mode=0o700)
    module = gui.parent / 'pair-test-qml/Synapse/Settings/System/libsynapse_settings_system_qml.so'
    hook = str(gui.parent / 'pairing-test-cli.py')
    module_bytes = module.read_bytes()
    assert hook.encode() in module_bytes or hook.encode('utf-16-le') in module_bytes
    artifacts = {str(p): digest(p) for p in [core, gui, module, gui.parent / 'pairing-test-cli.py']}
    fixture = pair.PairFixture()
    scenarios = []
    try:
        for locale in args.locales:
            assert locale in ['en_US', 'it_IT', 'ar']
            for mode in ['cancel-planning', 'cancel-plan', 'pin', 'passkey', 'confirmation', 'display-pin', 'display-passkey', 'cancel', 'hide', 'timeout']:
                fixture.reset()
                fixture.mode = mode if mode in ['pin', 'passkey', 'confirmation', 'display-pin', 'display-passkey'] else 'pin'
                fixture.display_delay_ms = 350
                screenshot = str(output / 'pairing-it_IT.png') if mode == 'pin' and locale == 'it_IT' else ''
                config = {'schema': 'synapse.settings.bluetooth.private-fixture/v1', 'core': str(core), 'libraryPath': str(library),
                    'bus': os.environ['DBUS_SESSION_BUS_ADDRESS'], 'mode': mode, 'screenshot': screenshot,
                    'promptScreenshot': str(output / 'pairing-prompt-it_IT.png') if screenshot else ''}
                config_file = gui.parent / 'pairing-fixture.json'
                config_file.write_text(json.dumps(config))
                config_file.chmod(0o600)
                env = {'PATH': '/usr/bin', 'LANG': locale + '.UTF-8', 'LC_ALL': locale + '.UTF-8',
                    'QT_QPA_PLATFORM': 'offscreen', 'QT_QUICK_BACKEND': 'software', 'QT_QUICK_CONTROLS_STYLE': 'Basic',
                    'QT_IM_MODULE': 'compose', 'QT_ACCESSIBILITY': '0', 'NO_AT_BRIDGE': '1',
                    'HOME': str(home), 'XDG_RUNTIME_DIR': str(runtime), 'XDG_CONFIG_HOME': str(home / 'config'),
                    'XDG_DATA_HOME': str(home / 'data'), 'XDG_CACHE_HOME': str(home / 'cache'), 'XDG_STATE_HOME': str(home / 'state'),
                    'DBUS_SESSION_BUS_ADDRESS': 'unix:path=/nonexistent', 'DBUS_SYSTEM_BUS_ADDRESS': 'unix:path=/nonexistent'}
                process = subprocess.run([str(gui)], env=env, capture_output=True, stdin=subprocess.DEVNULL, timeout=18)
                log = process.stdout + process.stderr
                assert len(log) <= 131072, 'Qt output limit'
                for secret in [pair.PIN, pair.KEY]:
                    assert secret not in log, 'Synthetic secret reached diagnostic output'
                (output / (locale + '-' + mode + '.log')).write_bytes(log)
                assert process.returncode == 0 and b'3 passed, 0 failed' in log, f'Qt scenario failed: {locale}/{mode}; see {output}'
                assert not any(marker in log for marker in [b'QWARN', b'QFATAL', b'FAIL!', b'Warning:']), 'unexpected Qt diagnostic'
                deadline = time.monotonic() + 1
                while len(fixture.agents) != 1 and time.monotonic() < deadline: time.sleep(.01)
                assert fixture.agents == {pair.DEFAULT: '/existing/default'}, 'existing agent not preserved'
                expected_pairs = 0 if mode in ['cancel-planning', 'cancel-plan'] else 1
                assert fixture.calls.count(['pair']) == expected_pairs, 'missing or replayed Pair'
                assert fixture.calls.count(['register']) == expected_pairs, 'unexpected agent lifetime'
                assert not any(call[0] == 'FORBIDDEN' for call in fixture.calls), 'unexpected mutation'
                scenarios.append({'locale': locale, 'mode': mode, 'qtPassed': 3, 'calls': fixture.calls.copy()})
    finally:
        fixture.close()
    assert artifacts == {p: digest(Path(p)) for p in artifacts}, 'artifact changed during qualification'
    receipt = {'schema': 'synapse.settings.bluetooth.native-fixture/v1', 'status': 'passed', 'privateBus': True,
        'pipeline': ['QML', 'typed-Qt', 'test-fd-wrapper', 'public-C-dispatcher', 'C-helper', 'synthetic-BlueZ'],
        'installed': False, 'activated': False, 'liveMutation': False, 'hardwareQualified': False,
        'nativePopupQualified': False, 'targetIsaQualified': False, 'defaultAgentQueue': 'synthetic-model', 'artifacts': artifacts, 'scenarios': scenarios}
    (output / 'receipt.json').write_text(json.dumps(receipt, indent=2) + '\n')
    (output / 'evidence.sha256').write_text(''.join(f'{digest(p)}  {p.name}\n' for p in sorted(output.iterdir()) if p.is_file()))
    print(f'PAIRING_NATIVE_PASS scenarios={len(scenarios)} evidence={output}')

if __name__ == '__main__': main()
