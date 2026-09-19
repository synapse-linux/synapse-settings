#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""QML -> Qt -> fixed private wrapper -> public C dispatcher -> C helper -> synthetic BlueZ."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile

spec = importlib.util.spec_from_file_location('control_fixture', Path(__file__).with_name('test-controls.py'))
control = importlib.util.module_from_spec(spec)
spec.loader.exec_module(control)
spec = importlib.util.spec_from_file_location('forget_fixture', Path(__file__).with_name('test-forget.py'))
forget = importlib.util.module_from_spec(spec); spec.loader.exec_module(forget)

def digest(path):
    assert path.stat().st_size < 32*1024*1024
    return hashlib.sha256(path.read_bytes()).hexdigest()

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--core', required=True, type=Path)
    parser.add_argument('--gui', required=True, type=Path)
    parser.add_argument('--library-path', required=True, type=Path)
    parser.add_argument('--output-root', required=True, type=Path)
    args = parser.parse_args()
    core, gui, library = args.core.resolve(), args.gui.resolve(), args.library_path.resolve()
    assert core.is_file() and gui.is_file() and library.is_dir()
    args.output_root.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix='run-', dir=args.output_root.resolve()))
    runtime, home = output/'runtime', output/'home'
    runtime.mkdir(mode=0o700); home.mkdir(mode=0o700)
    wrapper = gui.parent/'pairing-test-cli.py'
    module = gui.parent/'pair-test-qml/Synapse/Settings/System/libsynapse_settings_system_qml.so'
    assert str(wrapper).encode('utf-16-le') in module.read_bytes() or str(wrapper).encode() in module.read_bytes()
    artifacts = {str(p): digest(p) for p in [core, gui, wrapper, module]}
    fixture = forget.ForgetFixture()
    scenarios = []
    try:
        for locale in ['en_US', 'it_IT', 'ar']:
            for action, mode in [(a, 'apply') for a in control.ACTIONS] + [('trust', 'cancel'), ('connect', 'uncertain'), ('connect', 'timeout')] + [('forget', m) for m in ['apply', 'connected', 'cancel', 'uncertain', 'timeout', 'reappear']]:
                fixture.reset()
                if action == 'forget': fixture.connected = mode == 'connected'
                else: fixture.setup_action(action)
                fixture.mode = 'mismatch' if mode == 'uncertain' else mode if mode in ['timeout', 'reappear'] else 'delay'
                screenshot = str(output / (action + '-it_IT.png')) if locale == 'it_IT' and mode == 'apply' else ''
                config = {'schema': 'synapse.settings.bluetooth.private-fixture/v1', 'core': str(core),
                    'libraryPath': str(library), 'bus': os.environ['DBUS_SESSION_BUS_ADDRESS'],
                    'mode': mode, 'controlAction': action, 'screenshot': screenshot}
                path = gui.parent/'pairing-fixture.json'
                path.write_text(json.dumps(config)); path.chmod(0o600)
                env = {'PATH': '/usr/bin', 'LANG': locale+'.UTF-8', 'LC_ALL': locale+'.UTF-8',
                    'QT_QPA_PLATFORM': 'offscreen', 'QT_QUICK_BACKEND': 'software', 'QT_QUICK_CONTROLS_STYLE': 'Basic',
                    'QT_IM_MODULE': 'compose', 'QT_ACCESSIBILITY': '0', 'NO_AT_BRIDGE': '1',
                    'HOME': str(home), 'XDG_RUNTIME_DIR': str(runtime), 'XDG_CONFIG_HOME': str(home/'config'),
                    'XDG_DATA_HOME': str(home/'data'), 'XDG_CACHE_HOME': str(home/'cache'), 'XDG_STATE_HOME': str(home/'state'),
                    'DBUS_SESSION_BUS_ADDRESS': 'unix:path=/nonexistent', 'DBUS_SYSTEM_BUS_ADDRESS': 'unix:path=/nonexistent'}
                process = subprocess.run([str(gui)], env=env, capture_output=True, stdin=subprocess.DEVNULL, timeout=24)
                log = process.stdout + process.stderr
                assert len(log) <= 131072
                (output/(locale+'-'+action+'-'+mode+'.log')).write_bytes(log)
                assert process.returncode == 0 and b'3 passed, 0 failed' in log, f'Qt failed: {output}, {locale}/{action}/{mode}'
                assert not any(x in log for x in [b'QWARN', b'QFATAL', b'FAIL!', b'Warning:'])
                expected = {'connect': ['Connect'], 'disconnect': ['Disconnect'], 'trust': ['Trusted', True],
                    'untrust': ['Trusted', False], 'radio-on': ['Powered', True], 'radio-off': ['Powered', False], 'forget': ['remove']}[action]
                assert fixture.calls == ([] if mode == 'cancel' else [expected]), f'Unexpected/replayed mutation: {fixture.calls}'
                scenarios.append({'locale': locale, 'action': action, 'mode': mode, 'qtPassed': 3, 'calls': fixture.calls.copy()})
    finally: fixture.close()
    assert artifacts == {p: digest(Path(p)) for p in artifacts}
    receipt = {'schema': 'synapse.settings.bluetooth.controls.native-fixture/v1', 'status': 'passed', 'privateBus': True,
        'pipeline': ['QML', 'typed-Qt', 'private-command-wrapper', 'public-C-dispatcher', 'C-helper', 'synthetic-BlueZ'],
        'installed': False, 'activated': False, 'liveMutation': False, 'hardwareQualified': False,
        'nativePopupQualified': False, 'targetIsaQualified': False, 'realBluezQualified': False,
        'artifacts': artifacts, 'scenarios': scenarios}
    (output/'receipt.json').write_text(json.dumps(receipt, indent=2)+'\n')
    (output/'evidence.sha256').write_text(''.join(f'{digest(p)}  {p.name}\n' for p in sorted(output.iterdir()) if p.is_file()))
    print(f'CONTROLS_NATIVE_PASS scenarios={len(scenarios)} evidence={output}')

if __name__ == '__main__': main()
