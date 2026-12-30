#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Validate first-party graphical plugin manifests for synapse-settings."""
import json
from pathlib import Path
import re
import sys

REPO = Path(__file__).resolve().parent.parent
FORBIDDEN_EXEC_RE = re.compile(r'(?:^|\s)(?:sh|bash|zsh|/bin/|sudo|pkexec|nm-connection-editor)\b')


def check_no_shell_strings(obj, path='$'):
    if isinstance(obj, str):
        if FORBIDDEN_EXEC_RE.search(obj) or ';' in obj or '&&' in obj or '$(' in obj or '`' in obj:
            raise AssertionError(f'manifest field {path} looks executable/shell-like: {obj!r}')
    elif isinstance(obj, list):
        for idx, item in enumerate(obj):
            check_no_shell_strings(item, f'{path}[{idx}]')
    elif isinstance(obj, dict):
        for key, value in obj.items():
            check_no_shell_strings(value, f'{path}.{key}')


def main():
    manifest_path = REPO / 'gui' / 'plugin.json'
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    assert manifest['schema'] == 'synapse.graphical-plugin-manifest/v1'
    assert manifest['id'] == 'org.synapse.settings'
    assert manifest['hostApi'] == {
        'id': 'synapse.shell.graphical-plugin',
        'minimumVersion': 1,
        'maximumVersion': 1,
    }
    assert set(manifest['surfaces']) == {'window', 'settings-section', 'shell-panel'}
    assert manifest['accessibility']['keyboardNavigation'] is True
    assert manifest['accessibility']['screenReaderNames'] is True
    assert manifest['accessibility']['rightToLeftLayout'] is True
    assert manifest['accessibility']['focusPolicy'] == 'host-managed'
    assert manifest['statePolicy']['reload'] == 'defer-while-interaction-owner'
    assert manifest['statePolicy']['backendOwner'] == 'synapse.settings'

    expected_components = {
        'Main',
        'AudioSettings',
        'NetworkSettingsSection',
        'SessionNetworkSection',
        'SchedulerSettingsSection',
        'DesktopSettingsSection',
        'AudioPopupHost',
    }
    seen_components = set()
    for ep in manifest['entryPoints']:
        comp = ep['component']
        assert ep['surface'] in manifest['surfaces']
        assert (REPO / 'gui' / 'qml' / f'{comp}.qml').is_file(), f'missing QML component {comp}.qml'
        seen_components.add(comp)
    assert seen_components == expected_components
    check_no_shell_strings(manifest)

    # Also verify system/manifest.json stays valid alongside the primary manifest.
    sys_manifest = json.loads((REPO / 'system' / 'manifest.json').read_text(encoding='utf-8'))
    assert sys_manifest['schema'] == 'synapse.settings.system.integration/v1'
    assert sys_manifest['id'] == 'settings-system-controls'
    check_no_shell_strings(sys_manifest)

    print('plugin-manifest-check: PASS entryPoints=' + str(len(seen_components)) + ' system-manifest=OK')


if __name__ == '__main__':
    sys.exit(main())
