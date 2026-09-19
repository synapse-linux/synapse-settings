#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""Never installed. Fixed test adapter -> actual public C dispatcher -> actual C helper."""
import json
import os
from pathlib import Path
import sys

if __name__ == '__main__':
    config = json.loads(Path(__file__).with_name('pairing-fixture.json').read_text())
    assert config['schema'] == 'synapse.settings.bluetooth.private-fixture/v1'
    if config.get('batteriesFixture'):
        assert sys.argv[1:] in [['system', 'power', action, '--format', 'json'] for action in ['inventory', 'batteries-inventory']]
        config.setdefault('calls', []).append(sys.argv[1:])
        Path(__file__).with_name('pairing-fixture.json').write_text(json.dumps(config))
        os.environ['SYNAPSE_SYSTEM_TEST_BACKLIGHT'] = '/nonexistent'
        os.environ['SYNAPSE_SYSTEM_TEST_RFKILL_ROOT'] = '/nonexistent'
        os.environ['SYNAPSE_SYSTEM_TEST_OUTPUT_ROOT'] = '/nonexistent'
    elif config.get('powerFixture'):
        assert sys.argv[1:3] == ['system', 'power'] and sys.argv[3] in ['inventory', 'provider-inventory', 'battery-plan', 'battery-apply']
        config.setdefault('calls', []).append(sys.argv[1:])
        Path(__file__).with_name('pairing-fixture.json').write_text(json.dumps(config))
        os.environ['SYNAPSE_SYSTEM_TEST_BACKLIGHT'] = '/nonexistent'
        os.environ['SYNAPSE_SYSTEM_TEST_RFKILL_ROOT'] = '/nonexistent'
        os.environ['SYNAPSE_SYSTEM_TEST_OUTPUT_ROOT'] = '/nonexistent'
    elif 'outputsRoot' in config:
        assert sys.argv[1:] in [['system', 'display', action, '--format', 'json'] for action in ['inventory', 'outputs-inventory']]
        assert os.path.isabs(config['outputsRoot'])
        config.setdefault('calls', []).append(sys.argv[1:])
        Path(__file__).with_name('pairing-fixture.json').write_text(json.dumps(config))
        os.environ['SYNAPSE_SYSTEM_TEST_OUTPUT_ROOT'] = config['outputsRoot']
        os.environ['XDG_RUNTIME_DIR'] = config['outputsRoot']
        os.environ['WAYLAND_DISPLAY'] = 'wayland-fixture'
        os.environ['SYNAPSE_SYSTEM_TEST_BACKLIGHT'] = '/nonexistent'
        os.environ['SYNAPSE_SYSTEM_TEST_RFKILL_ROOT'] = '/nonexistent'
    else:
        assert sys.argv[1:3] == ['system', 'bluetooth']
    core = config['core']
    assert os.path.isabs(core) and config['bus'].startswith('unix:')
    os.environ['SYNAPSE_SYSTEM_TEST_BUS'] = config['bus']
    os.environ['SYNAPSE_SYSTEM_TEST_PAIR_MS'] = '3000'
    if 'rfkillRoot' in config:
        assert os.path.isabs(config['rfkillRoot'])
        os.environ['SYNAPSE_SYSTEM_TEST_RFKILL_ROOT'] = config['rfkillRoot']
    os.environ['LD_LIBRARY_PATH'] = config['libraryPath']
    os.execv(core, [core, *sys.argv[1:]])
