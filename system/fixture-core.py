#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Test-only fixed-path command peer, not installed.
import json
import socket
from pathlib import Path
import sys
import time

config = Path(__file__).with_suffix('.json')
s = json.loads(config.read_text())
args = sys.argv[1:]
s.setdefault('calls', []).append(args)
config.write_text(json.dumps(s))
if s.get('delay'): time.sleep(s['delay'])
assert args[0] == 'system'
args = args[1:]
mode = s.get('mode', 'normal')
if mode == 'oversized':
    sys.stdout.write('x' * 140000)
    raise SystemExit(0)
if mode == 'invalid':
    print('{"schema":"wrong/v19"}')
    raise SystemExit(0)
domain, action = args[:2]
id = 'a' * 64
kind = {'display': 'backlight', 'bluetooth': 'adapter', 'power': 'profile'}[domain]
label = 'power-saver' if domain == 'power' else '<b>Fixture device</b>'
level = s.get('level', 40) if domain == 'display' else 0
if action == 'inventory':
    state = {'display': 'available', 'bluetooth': 'on', 'power': 'available'}[domain]
    items = [{'id': id, 'kind': kind, 'label': label, 'state': state, 'level': level, 'writable': True}]
    if domain == 'power': items.append({'id': 'b'*64, 'kind': 'profile', 'label': 'balanced', 'state': 'active', 'level': 1, 'writable': False})
    if domain == 'bluetooth':
        items[0].update(scanAvailable=True, discovering=False)
        if mode == 'scan-legacy': items[0].pop('scanAvailable'); items[0].pop('discovering')
        if mode == 'scan-bad-cap': items[0]['scanAvailable'] = 'true'
        if mode == 'scan-bad-state': items[0]['state'] = 'off'; items[0]['writable'] = False
        if mode == 'scan-bad-discovering': items[0]['discovering'] = 1
    if mode.startswith('control'):
        items = [{'id': id, 'kind': 'device', 'label': label, 'state': 'connected' if s.get('connected') else 'paired',
            'level': 0, 'writable': False, 'trusted': False, 'controls': ['disconnect' if s.get('connected') else 'connect', 'trust']}]
        if mode == 'control-bad-actions': items[0]['controls'] = ['forget']
        if mode == 'control-bad-duplicate': items[0]['controls'] = ['connect', 'connect']
        if mode == 'control-bad-bool': items[0]['trusted'] = 'false'
        if mode == 'control-bad-state': items[0]['state'] = 'unpaired'
        if mode == 'control-bad-radio': items[0]['radioState'] = 'on'
    if mode.startswith('forget'):
        items = [{'id': id, 'kind': 'device', 'label': label, 'state': 'paired', 'level': 0, 'writable': False, 'forgettable': True}]
        if mode == 'forget-missing-cap': items[0].pop('forgettable')
        if mode == 'forget-bad-cap': items[0]['forgettable'] = 'true'
        if mode == 'forget-bad-kind': items[0].update(kind='adapter', state='on')
        if mode == 'forget-in-old-controls': items[0]['controls'] = ['forget']
        if s.get('removed'): items = [{'id': 'b'*64, 'kind': 'adapter', 'label': 'Fixture adapter', 'state': 'on', 'level': 0, 'writable': True}]
    if mode.startswith('blocking'):
        blocked = s.get('blocked', mode == 'blocking-unblock')
        items = [{'id': id, 'kind': 'device', 'label': label, 'state': 'paired', 'level': 0, 'writable': False,
                  'blocked': blocked, 'blockControls': ['unblock' if blocked else 'block']}]
        if mode == 'blocking-legacy': items[0].pop('blocked'); items[0].pop('blockControls')
        if mode == 'blocking-bad-bool': items[0]['blocked'] = 0
        if mode == 'blocking-bad-cap': items[0]['blockControls'] = ['block', 'unblock']
        if mode == 'blocking-bad-action': items[0]['blockControls'] = ['radio-on']
        if mode == 'blocking-bad-kind': items[0].update(kind='adapter', state='on')
        if mode == 'blocking-unknown': items[0].pop('blocked')
        if mode == 'blocking-bad-state': items[0]['blocked'] = True
        if mode == 'blocking-bad-pair': items[0].update(state='unpaired', pairable=True, blocked=True, blockControls=['unblock'])
        if mode == 'blocking-bad-connect': items[0].update(blocked=True, blockControls=['unblock'], controls=['connect'])
    reply = dict(schema='synapse.settings.system.inventory/v1', domain=domain, available=True, reason='none', revision='c'*64, holds=0, items=items)
elif action == 'batteries-inventory':
    row = dict(id=id, present=True, state='discharging', updatedAt=1700000000, percentageMilliPercent=54125,
        energyMilliWh=27063, fullMilliWh=50000, designMilliWh=60000, healthMilliPercent=83333, rateMilliW=8250,
        cycles=120, timeToEmptySeconds=11809, timeToFullSeconds=None, thresholdSupported=True, thresholdEnabled=False,
        thresholdStartPercent=75, thresholdEndPercent=80, thresholdSettings=3)
    reply = dict(schema='synapse.settings.power.batteries.inventory/v1', available=True, reason='none', onBattery=True, items=[row])
    if mode == 'batteries-major': reply['schema'] = reply['schema'].replace('/v1','/v2')
    if mode == 'batteries-extra': reply['applyAvailable'] = True
    if mode == 'batteries-bool': reply['onBattery'] = 1
    if mode == 'batteries-reason': reply['reason'] = 'timeout'
    if mode == 'batteries-id': row['id'] = 'not-an-id'
    if mode == 'batteries-duplicate': reply['items'].append(row)
    if mode == 'batteries-many': reply['items'] = [dict(row,id=f'{i:064x}') for i in range(9)]
    if mode == 'batteries-row-extra': row['NativePath'] = '/private'
    if mode == 'batteries-missing': row.pop('thresholdSettings')
    if mode == 'batteries-number': row['energyMilliWh'] = True
    if mode == 'batteries-fraction': row['percentageMilliPercent'] = 0.25
    if mode == 'batteries-range': row['percentageMilliPercent'] = 100001
    if mode == 'batteries-time': row['timeToEmptySeconds'] = 0
    if mode == 'batteries-epoch': row['updatedAt'] = 253402300800
    if mode == 'batteries-threshold': row['thresholdEnabled'] = 1
    if mode == 'batteries-limits': row['thresholdStartPercent'] = 101
    if mode == 'batteries-state': row['state'] = 'broken'
    if mode == 'batteries-direction': row['timeToFullSeconds'] = 42
    if mode == 'batteries-health': row['designMilliWh'] = None
    if mode == 'batteries-absent-bad': row['present'] = False
    if mode in ['batteries-absent','batteries-unknown']:
        row.update({k:None for k in row if k not in ['id','present','state']});row.update(present=mode!='batteries-absent',state='unknown')
    if mode == 'batteries-empty': reply['items'] = []
    if mode == 'batteries-unavailable': reply.update(available=False,reason='provider-unavailable',onBattery=None,items=[])
    print(json.dumps(reply)); raise SystemExit(3 if mode in ['batteries-exit','batteries-unavailable'] else 0)
elif action == 'provider-inventory':
    reply = dict(schema='synapse.settings.power.provider.inventory/v1', available=True, reason='none', id=id,
        activeProfile='balanced', holds=0, degradation='none', batteryAware=s.get('battery', False))
    if mode == 'power-inv-major': reply['schema'] = 'wrong/v1'
    if mode == 'power-inv-extra': reply['write'] = True
    if mode == 'power-inv-bool': reply['batteryAware'] = 1
    if mode == 'power-inv-holds': reply['holds'] = True
    if mode == 'power-inv-profile': reply['activeProfile'] = 'turbo'
    if mode == 'power-inv-degraded': reply['degradation'] = 'raw-reason'
    if mode == 'power-inv-id': reply['id'] = 'other'
    if mode == 'power-inv-missing': reply.pop('batteryAware')
    if mode == 'power-legacy': reply['batteryAware'] = None
    if mode == 'power-holds': reply['holds'] = 1
    if mode == 'power-unknown-holds': reply['holds'] = None
    if mode == 'power-unknown': reply.update(batteryAware=None, holds=None, degradation='unknown')
    print(json.dumps(reply)); raise SystemExit(0)
elif action in ['battery-plan', 'battery-apply']:
    apply = action == 'battery-apply'; requested = args[3] == 'enable'; original = s.get('battery', False)
    reply = dict(schema='synapse.settings.power.battery.'+('result/v1' if apply else 'plan/v1'), id=args[2], requested=requested,
        original=original, observed=requested if apply else original, status='applied' if apply else 'planned', reason='none', attempted=apply, applied=apply)
    if not apply:
        reply['confirmation'] = 'd'*64
        if mode == 'power-plan-extra': reply['extra'] = True
        if mode == 'power-plan-family': reply['schema'] = 'synapse.settings.bluetooth.block.plan/v1'
        if mode == 'power-plan-ack': reply['confirmation'] = ''
        if mode == 'power-plan-original': reply['original'] = requested
        if mode == 'power-plan-observed': reply['observed'] = requested
        if mode == 'power-plan-bool': reply['attempted'] = 0
    else:
        if mode == 'power-uncertain': reply.update(status='uncertain', applied=False, reason='request-failed')
        if mode == 'power-false-success': reply['attempted'] = False
        if mode == 'power-extra-result': reply['confirmation'] = 'd'*64
        s['battery'] = requested; config.write_text(json.dumps(s))
    print(json.dumps(reply)); raise SystemExit(1 if apply and mode == 'power-uncertain' else 0)
elif action == 'outputs-inventory':
    if mode == 'outputs-environment':
        import os
        assert set(os.environ) <= {'LANG', 'LC_ALL', 'XDG_RUNTIME_DIR', 'WAYLAND_DISPLAY', 'WAYLAND_SOCKET'}
        assert os.environ['WAYLAND_DISPLAY'] == 'wayland-unit'
        assert os.environ['LANG'] == os.environ['LC_ALL'] == 'C.UTF-8'
        assert os.environ['WAYLAND_SOCKET'] == 'invalid-unit-fd' # Context forwarded only for core rejection, never an inherited fd.
        for fd in range(3, 32):
            try: os.fstat(fd)
            except OSError: continue
            raise AssertionError('unexpected inherited descriptor')
    m = dict(id='b'*64, width=1920, height=1080, refreshMilliHz=59940, preferred=True)
    row = dict(id=id, label='DP-1', enabled=True, currentModeId='b'*64, x=-1920, y=0, transform=1, scale256=320, adaptiveSync=False, modes=[m])
    reply = dict(schema='synapse.settings.display.outputs.inventory/v1', available=True, reason='none', protocolVersion=4, items=[row])
    if mode == 'outputs-major': reply['schema'] = reply['schema'].replace('/v1','/v2')
    if mode == 'outputs-extra': reply['socket'] = '/private'
    if mode == 'outputs-numeric': row['enabled'] = 1
    if mode == 'outputs-reason': reply['reason'] = 'unsupported-provider'
    if mode == 'outputs-version': reply['protocolVersion'] = True
    if mode == 'outputs-label': row['label'] = '<b>private</b>'
    if mode == 'outputs-duplicate': reply['items'].append(row)
    if mode == 'outputs-row-extra': row['applyAvailable'] = True
    if mode == 'outputs-null-pair': row['y'] = None
    if mode == 'outputs-scale': row['scale256'] = 0
    if mode == 'outputs-transform': row['transform'] = 8
    if mode == 'outputs-vrr': row['adaptiveSync'] = 1
    if mode == 'outputs-foreign': row['currentModeId'] = 'c'*64
    if mode == 'outputs-disabled-bad': row['enabled'] = False
    if mode == 'outputs-mode-extra': m['custom'] = True
    if mode == 'outputs-mode-head': m['id'] = id
    if mode == 'outputs-mode-bool': m['width'] = True
    if mode == 'outputs-mode-null': m['height'] = None
    if mode == 'outputs-mode-size': m['height'] = 0
    if mode == 'outputs-mode-rate': m['refreshMilliHz'] = 0
    if mode == 'outputs-mode-duplicate': row['modes'].append(m)
    if mode == 'outputs-mode-missing': del m['preferred']
    if mode == 'outputs-v1-bad': reply['protocolVersion'] = 1
    if mode == 'outputs-v1': reply['protocolVersion'] = 1; row['adaptiveSync'] = None
    if mode == 'outputs-unknown':
        row.update(currentModeId=None,x=None,y=None,scale256=None,transform=None,adaptiveSync=None)
        m.update(width=None,height=None,refreshMilliHz=None)
    if mode == 'outputs-unavailable': reply.update(available=False,reason='unsupported-provider',protocolVersion=0,items=[])
    print(json.dumps(reply)); raise SystemExit(0 if reply['available'] else 3)
elif action == 'rfkill-inventory':
    soft = not s.get('rfkillApplied', False); hard = mode == 'rfkill-hard'
    row = dict(id=id,label=label,softBlocked=soft,hardBlocked=hard,hardBlockReason='signal' if hard else 'none',
               unblockAvailable=soft and not hard,reason='hardware-blocked' if hard else 'none' if soft else 'already-unblocked')
    reply = dict(schema='synapse.settings.bluetooth.rfkill.inventory/v1',available=True,reason='none',items=[row])
    if mode == 'rfkill-inv-major': reply['schema'] = reply['schema'].replace('/v1','/v2')
    if mode == 'rfkill-inv-extra': reply['path'] = '/sys/untrusted'
    if mode == 'rfkill-inv-numeric': row['softBlocked'] = 1
    if mode == 'rfkill-inv-reason': row['hardBlockReason'] = 'signal'
    if mode == 'rfkill-inv-cap': row['unblockAvailable'] = 'true'
    if mode == 'rfkill-inv-state': row['softBlocked'] = False
    if mode == 'rfkill-inv-duplicate': reply['items'].append(row)
    if mode == 'rfkill-inv-kind': row['kind'] = 'adapter'
    if mode == 'rfkill-inv-null': row['hardBlocked'] = None
elif action in ['rfkill-plan', 'rfkill-apply']:
    applying = action == 'rfkill-apply'
    reply = dict(schema='synapse.settings.bluetooth.rfkill.'+('result' if applying else 'plan')+'/v1',id=args[2],label=label,
        status='applied' if applying else 'planned',reason='none',attempted=applying,applied=applying,softBlocked=not applying,hardBlocked=False,hardBlockReason='none')
    if not applying: reply['confirmation'] = 'd'*64
    if mode == 'rfkill-major': reply['schema'] = reply['schema'].replace('/v1','/v2')
    if mode == 'rfkill-family': reply['schema'] = reply['schema'].replace('.rfkill.','.block.')
    if mode == 'rfkill-label': reply['label'] = 'Substitute'
    if mode == 'rfkill-ack' and not applying: reply['confirmation'] = 'bad'
    if applying:
        assert len(args) == 7 and args[3] == '--confirm'
        if mode == 'rfkill-false-success': reply['softBlocked'] = True
        if mode == 'rfkill-extra-result': reply['powered'] = True
        if mode == 'rfkill-uncertain': reply.update(status='uncertain',reason='request-failed',applied=False)
        s['rfkillApplied'] = True; config.write_text(json.dumps(s))
elif action in ['scan-plan', 'scan-apply']:
    applying = action == 'scan-apply'; cancelled = False
    if applying:
        assert args[-4:-2] == ['--cancel-fd', '3']
        peer = socket.socket(fileno=3); peer.settimeout(.35)
        try: cancelled = peer.recv(65) == b'{"schema":"synapse.settings.bluetooth.scan.cancel/v1"}'
        except TimeoutError: pass
        peer.close()
    reply = dict(schema='synapse.settings.bluetooth.scan.' + ('result' if applying else 'plan') + '/v1', id=args[2], label=label,
        status='cancelled' if cancelled else 'complete' if applying else 'planned', reason='cancelled' if cancelled else 'none', durationMs=5000,
        attempted=applying, started=applying, stopAttempted=applying, sessionReleased=applying, cancelRequested=cancelled, discovering=True)
    if not applying: reply['confirmation'] = 'd'*64
    if mode == 'scan-major': reply['schema'] = reply['schema'].replace('/v1','/v2')
    if mode == 'scan-family': reply['schema'] = reply['schema'].replace('.scan.','.control.')
    if mode == 'scan-extra': reply['radioStopped'] = True
    if mode == 'scan-numeric': reply['discovering'] = 1
    if applying:
        if mode == 'scan-false-success': reply['sessionReleased'] = False
        if mode == 'scan-uncertain': reply.update(status='uncertain',reason='request-failed',sessionReleased=False)
elif action in ['block-plan', 'block-apply']:
    applying = action == 'block-apply'; requested = args[3] == 'block'
    reply = dict(schema='synapse.settings.bluetooth.block.' + ('result' if applying else 'plan') + '/v1',
        id=args[2], action=args[3], kind='device', label=label, requested=requested, original=not requested, observed=requested if applying else not requested,
        connectedDevices=0, attempted=applying, applied=applying, status='applied' if applying else 'planned', reason='none')
    if not applying: reply['confirmation'] = 'd'*64
    if mode == 'blocking-major': reply['schema'] = reply['schema'].replace('/v1','/v2')
    if mode == 'blocking-family': reply['schema'] = reply['schema'].replace('.block.','.control.')
    if mode == 'blocking-observation': reply['observed'] = 1
    if mode == 'blocking-extra': reply['kernelEnforced'] = True
    if applying:
        if mode == 'blocking-false-success': reply['observed'] = not requested
        if mode == 'blocking-uncertain': reply.update(status='uncertain', reason='request-failed', applied=False)
        s['blocked'] = requested; config.write_text(json.dumps(s))
elif action in ['forget-plan', 'forget-apply']:
    applying = action == 'forget-apply'
    reply = dict(schema='synapse.settings.bluetooth.forget.' + ('result' if applying else 'plan') + '/v1',
        id=args[2], action='forget', kind='device', label=label, requested=False, original=True, observed=not applying,
        connectedDevices=0, attempted=applying, applied=applying, status='applied' if applying else 'planned', reason='none')
    if not applying: reply['confirmation'] = 'd'*64
    if mode == 'forget-bad-major': reply['schema'] = reply['schema'].replace('/v1', '/v2')
    if mode == 'forget-wrong-family': reply['schema'] = reply['schema'].replace('.forget.', '.control.')
    if mode == 'forget-bad-observation': reply['observed'] = 1
    if mode == 'forget-extra': reply['erasedKeys'] = True
    if applying:
        if mode == 'forget-false-success': reply['observed'] = True
        if mode == 'forget-uncertain': reply.update(status='uncertain', reason='readback-failed', applied=False)
        s['removed'] = True; config.write_text(json.dumps(s))
elif action in ['control-plan', 'control-apply']:
    applying = action == 'control-apply'
    reply = dict(schema='synapse.settings.bluetooth.control.' + ('result' if applying else 'plan') + '/v1',
        id=args[2], action=args[3], kind='device', label=label, requested=True, original=False,
        observed=applying, connectedDevices=0, attempted=applying, applied=applying,
        status='applied' if applying else 'planned', reason='none')
    if not applying: reply['confirmation'] = 'd'*64
    if mode == 'control-bad-major': reply['schema'] = reply['schema'].replace('/v1', '/v2')
    if mode == 'control-extra': reply['unexpected'] = True
    if mode == 'control-wrong-action': reply['action'] = 'radio-on'
    if mode == 'control-bad-requested': reply['requested'] = 1
    if mode == 'control-no-ack' and not applying: reply.pop('confirmation')
    if mode == 'control-false-success' and applying: reply['observed'] = False
    if mode == 'control-conflict' and applying: reply.update(status='conflict', reason='state-conflict', attempted=False, applied=False, observed=False)
    if applying:
        s['connected'] = True; config.write_text(json.dumps(s))
else:
    value = int(args[3])
    reply = dict(schema=f'synapse.settings.system.{action}/v1', domain=domain, id=args[2],
        status='planned' if action == 'plan' else 'applied', reason='none', requested=value, original=level,
        observed=level if action == 'plan' else 0 if domain == 'bluetooth' else value,
        effective=0 if domain == 'bluetooth' else value, kind=kind, label=label, attempted=action == 'apply', applied=action == 'apply')
    if action == 'plan': reply['confirmation'] = 'd' * 64
    elif mode == 'uncertain':
        reply.update(status='uncertain', reason='readback-failed', applied=False, observed=level)
    elif mode == 'fake-success':
        reply.update(attempted=False)
    else:
        s['level'] = value
        config.write_text(json.dumps(s))
if mode == 'duplicate':
    text = json.dumps(reply)
    print('{"domain":"wrong",' + text[1:])
else:
    print(json.dumps(reply))
raise SystemExit(1 if action == 'rfkill-apply' and mode == 'rfkill-uncertain' else 1 if action == 'scan-apply' and mode == 'scan-uncertain' else 4 if action == 'control-apply' and mode == 'control-conflict' else 1 if (action == 'apply' and mode == 'uncertain') or (action == 'forget-apply' and mode == 'forget-uncertain') or (action == 'block-apply' and mode == 'blocking-uncertain') else 0)
