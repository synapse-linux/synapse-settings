#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Frozen build-time integration profile. No hooks, discovery, execution or installation."""
import json
from pathlib import Path
import sys

EXPECTED = {
    'schema': 'synapse.settings.system.integration/v1', 'id': 'settings-system-controls',
    'version': '0.1.0-dev11', 'hostApiMajor': 1, 'surfaceApi': 'synapse.settings.system.surface/v1',
    'surfaces': ['settings-section'], 'domains': ['bluetooth', 'display', 'power'],
    'qmlModule': 'Synapse.Settings.System', 'qmlVersion': '1.0', 'entryPoint': 'SystemSection.qml',
    'requiredQmlModules': ['QtQuick', 'QtQuick.Layouts', 'QtQuick.Controls', 'QtQuick.Controls.Basic'],
    'core': '/usr/bin/synapse-settings', 'commandPrefix': ['system'],
    'helper': '/usr/lib/synapse-settings/system-controls',
    'optionalProviders': ['org.bluez', 'org.freedesktop.login1', 'org.freedesktop.UPower.PowerProfiles', 'org.freedesktop.UPower'],
    'optionalWaylandProtocols': ['zwlr_output_manager_v1:1-4'],
    'capabilities': ['read-only-battery-inventory', 'power-provider-diagnostics', 'explicit-provider-battery-awareness', 'read-only-wayland-output-inventory', 'system-inventory', 'bounded-bluetooth-discovery', 'caller-scoped-bluetooth-discovery-cancel', 'outgoing-bluetooth-pairing-sbp1', 'explicit-bluetooth-device-radio-controls', 'explicit-bluetooth-device-removal', 'explicit-bluetooth-device-blocking', 'explicit-bluetooth-rfkill-diagnostics-unblock', 'backlight', 'manual-power-profile'],
    'optional': True, 'canonicalComposition': False, 'qualification': 'source-candidate',
}

def unique(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError('duplicate key')
        result[key] = value
    return result

def validate(path):
    if path.is_symlink() or not path.is_file() or path.stat().st_size > 4096:
        raise ValueError('invalid manifest file')
    doc = json.loads(path.read_bytes().decode('utf-8'), object_pairs_hook=unique)
    if json.dumps(doc, sort_keys=True) != json.dumps(EXPECTED, sort_keys=True):
        raise ValueError('unsupported integration profile')
    return doc

if __name__ == '__main__':
    try:
        if len(sys.argv) != 2:
            raise ValueError('usage: validate-manifest.py <manifest>')
        validate(Path(sys.argv[1]))
    except (OSError, UnicodeError, ValueError) as error:
        print('Settings system manifest rejected: ' + str(error), file=sys.stderr)
        raise SystemExit(2)
