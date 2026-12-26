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
    assert manifest['schema'] == 'synapse.graphics.plugin-manifest/v1'
    assert manifest['id'] == 'org.synapse.settings'
    assert manifest['license'] == 'MIT'
    assert manifest['supportedHostApi'] == '>=0.1 <1.0'
    assert manifest['localization']['policy'] == 'synapse-pinned-64-locales'
    assert manifest['localization']['fallbackLocale'] == 'en_US'
    assert manifest['localization']['catalogCount'] == 64
    assert (REPO / 'gui' / 'qml' / manifest['entryPoint']).is_file()

    section_ids = set()
    for section in manifest['sections']:
        assert section['id'] not in section_ids
        section_ids.add(section['id'])
        assert (REPO / 'gui' / 'qml' / section['entryPoint']).is_file(), section['entryPoint']
        assert section['bridgeType']
        assert section['schemas']
    assert section_ids == {'audio', 'network', 'session-network', 'scheduler', 'desktop'}
    check_no_shell_strings(manifest)

    # Also verify system/manifest.json stays valid alongside the primary manifest.
    sys_manifest = json.loads((REPO / 'system' / 'manifest.json').read_text(encoding='utf-8'))
    assert sys_manifest['schema'] == 'synapse.settings.system.integration/v1'
    assert sys_manifest['id'] == 'settings-system-controls'
    check_no_shell_strings(sys_manifest)

    print('plugin-manifest-check: PASS sections=' + str(len(section_ids)) + ' system-manifest=OK')


if __name__ == '__main__':
    sys.exit(main())
