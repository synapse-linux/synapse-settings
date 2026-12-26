#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import importlib.util
import json
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('manifest_check', ROOT/'validate-manifest.py')
manifest = importlib.util.module_from_spec(spec)
spec.loader.exec_module(manifest)

class SourceTests(unittest.TestCase):
    def test_manifest_exact_profile_and_rejections(self):
        self.assertEqual(manifest.validate(ROOT/'manifest.json'), manifest.EXPECTED)
        self.assertEqual(json.loads((ROOT/'manifest.schema.json').read_text())['const'], manifest.EXPECTED)
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary)/'manifest.json'
            for key, value in [('hostApiMajor', 2), ('hostApiMajor', True), ('hostApiMajor', 1.0),
                               ('core', '/tmp/untrusted'), ('entryPoint', '../escape.qml'),
                               ('canonicalComposition', True), ('hooks', ['sh']), ('schema', 'unknown/v1')]:
                payload = dict(manifest.EXPECTED, **{key: value})
                path.write_text(json.dumps(payload))
                with self.assertRaises(ValueError): manifest.validate(path)
            path.write_text('{"hostApiMajor":2,' + json.dumps(manifest.EXPECTED)[1:])
            with self.assertRaises(ValueError): manifest.validate(path)
            path.unlink(); path.symlink_to(ROOT/'manifest.json')
            with self.assertRaises(ValueError): manifest.validate(path)
    def test_all_locales_ids_and_placeholders(self):
        ids = None
        paths = sorted((ROOT/'i18n').glob('*.ts'))
        self.assertEqual(len(paths), 64)
        for path in paths:
            ts = ET.parse(path).getroot()
            messages = ts.findall('.//message')
            found = {m.attrib['id'] for m in messages}
            self.assertEqual(len(messages), len(found))
            if ids is None: ids = found
            self.assertEqual(found, ids)
            for m in messages:
                self.assertTrue(m.attrib['id'].startswith('synapse.settings.system.'))
                translated = m.find('translation')
                if path.stem in ('en_US', 'it_IT'):
                    self.assertNotIn('type', translated.attrib)
                    self.assertEqual(sorted(re.findall(r'%[1-9]', m.findtext('source'))), sorted(re.findall(r'%[1-9]', translated.text)))
                else:
                    self.assertEqual(translated.attrib.get('type'), 'unfinished')
        before = {p.name: p.read_bytes() for p in paths}
        subprocess.run(['python3', '-B', str(ROOT/'generate-locales.py')], check=True, timeout=5)
        self.assertEqual(before, {p.name: p.read_bytes() for p in paths})
    def test_qml_has_no_transport_or_executable_authority(self):
        qml = (ROOT/'SystemSection.qml').read_text() + (ROOT/'SystemPairingCard.qml').read_text()
        for forbidden in ['JSON.parse', 'Process {', 'Quickshell.Io', 'Quickshell.Bluetooth', 'PowerProfiles', 'XMLHttpRequest', 'startDetached']:
            self.assertNotIn(forbidden, qml)
        self.assertIn('textFormat: Text.PlainText', qml)
        self.assertIn('onPressed: backend.armConfirmation()', qml)
        self.assertIn('onCanceled: backend.cancelConfirmationPress()', qml)
        self.assertIn('hostApiMajor === 1 && SystemStrings.ready', qml)
    def test_production_routes_are_fixed_and_no_service_is_started(self):
        bridge = (ROOT/'bridge.cpp').read_text()
        core = (ROOT/'core.c').read_text()
        primary = (ROOT.parent/'src/synapse_settings.c').read_text()
        self.assertIn('QStringLiteral("/usr/bin/synapse-settings")', bridge)
        self.assertIn('argv.prepend(QStringLiteral("system"))', bridge)
        self.assertIn('execv(helper, argv)', primary)
        self.assertIn('const char *helper = "/usr/lib/synapse-settings/system-controls"', primary)
        self.assertIn('sd_bus_message_set_auto_start(m, 0)', core)
        self.assertIn('sd_bus_message_set_allow_interactive_authorization(m, 0)', core)
        self.assertNotIn('RegisterAgent', core)
        self.assertNotIn('RequestDefaultAgent', core)
        self.assertNotIn('StartUnit', core)
        self.assertNotIn('system(', core)
        self.assertNotIn('popen(', core)
    def test_batteries_are_explicit_read_only_and_separate_from_batteryaware(self):
        core=(ROOT/'batteries.c').read_text();bridge=(ROOT/'bridge.cpp').read_text();qml=(ROOT/'SystemSection.qml').read_text()
        for forbidden in ['"Set"', '"Refresh"', '"EnableChargeThreshold"', '"GetHistory"', '"StartServiceByName"', '"StartUnit"', 'sd_bus_open_system', 'system(', 'popen(', 'PR_SET_DUMPABLE', 'SBP1', '/sys/']:
            self.assertNotIn(forbidden,core)
        for required in ['"GetAll"','"EnumerateDevices"','"GetDisplayDevice"','sd_bus_message_set_auto_start(message, 0)','sd_bus_message_set_allow_interactive_authorization(message, 0)','unix:path=/run/dbus/system_bus_socket','unix:path=/nonexistent']:
            self.assertIn(required,core)
        self.assertIn('synapse.settings.power.batteries.inventory/v1',core)
        self.assertIn('void SystemBackend::refreshBatteries()',bridge)
        self.assertIn('onClicked: backend.refreshBatteries()',qml)
        self.assertEqual(qml.count('backend.refreshBatteries()'),1)
        self.assertNotIn('Quickshell.Services.UPower',qml)
        self.assertIn('BatteryAware',(ROOT/'power.c').read_text())
    def test_battery_protection_copy_uses_nullable_support_not_model_or_percentage(self):
        qml=(ROOT/'SystemSection.qml').read_text()
        helper=qml.split('function batteryProtectionText(row) {',1)[1].split('function rowLabel',1)[0]
        self.assertLess(helper.index('!row.thresholdSupportedKnown'),helper.index('!row.thresholdSupported)'))
        self.assertLess(helper.index('batteries-protection-unsupported'),helper.index('batteries-configured-limits'))
        self.assertIn('root.batteryProtectionText(batteryRow.modelData)',qml)
        for forbidden in ['MacBook','sys_vendor','percentageMilliPercent','backend.','prepare','Process','JSON.parse']:
            self.assertNotIn(forbidden,helper)
    def test_primary_registry_contains_all_seven_without_duplicate_audio(self):
        source = (ROOT.parent/'src/synapse_settings.c').read_text()
        literal = re.search(r'puts\("(\{\\"schema\\":\\"synapse.settings.sections/v3.*)"\);', source).group(1)
        payload = json.loads(json.loads('"' + literal + '"'))
        found = [x['id'] for x in payload['sections']]
        self.assertEqual(set(found), {'layers', 'input', 'audio', 'themes', 'bluetooth', 'display', 'power'})
        self.assertEqual(len(found), 7)
    def test_qmltypes_match_cpp_property_names(self):
        header = (ROOT/'bridge.h').read_text()
        props = set(re.findall(r'Q_PROPERTY\(\w+ (\w+) ', header))
        types = (ROOT/'system.qmltypes').read_text().split('name: "SystemStrings"')[0]
        self.assertEqual(props, set(re.findall(r'Property \{ name: "([^"]+)"', types)))
        pair_header = (ROOT/'pair_bridge.h').read_text()
        pair_types = (ROOT/'system.qmltypes').read_text().split('name: "BluetoothPairing"')[1]
        self.assertEqual(set(re.findall(r'Q_PROPERTY\(\w+ (\w+) ', pair_header)), set(re.findall(r'Property \{ name: "([^"]+)"', pair_types)))

    def test_pairing_has_no_default_agent_trust_or_external_runtime(self):
        agent = (ROOT/'pairing.c').read_text()
        for forbidden in ['RequestDefaultAgent', '"Connect"', '"CancelPairing"', '"Trusted"', 'StartUnit', 'system(', 'popen(']:
            self.assertNotIn(forbidden, agent)
        self.assertIn('"RegisterAgent","os",AGENT,"KeyboardDisplay"', agent)
        self.assertIn('sd_bus_message_set_auto_start(m, 0)', agent)
        self.assertIn('sd_bus_message_set_allow_interactive_authorization(m, 0)', agent)
        self.assertIn('sd_bus_message_sensitive(reply)', agent)
        self.assertIn('SO_PEERCRED', agent)
        self.assertIn('peer.pid==getppid()', agent)
        for file in ['pair_command.cpp', 'pairing.c']:
            self.assertIn('PR_SET_DUMPABLE,0', (ROOT/file).read_text())
        qml = (ROOT/'SystemPairingCard.qml').read_text()
        self.assertIn('input.text = ""', qml)
        self.assertIn('echoMode: TextInput.Password', qml)
        self.assertIn('onPressed: root.controller.arm()', qml)
        self.assertIn('onCanceled: root.controller.disarm()', qml)
        self.assertNotIn('input.clear()', qml)

    def test_control_schema_types_versions_actions_and_readback(self):
        from jsonschema import Draft202012Validator, ValidationError
        schema = Draft202012Validator(json.loads((ROOT/'control.schema.json').read_text()))
        plan = dict(schema='synapse.settings.bluetooth.control.plan/v1', id='a'*64, action='connect', kind='device',
            label='Fixture', status='planned', reason='none', requested=True, original=False, observed=False,
            connectedDevices=0, attempted=False, applied=False, confirmation='b'*64)
        schema.validate(plan)
        for patch in [{'schema': 'synapse.settings.bluetooth.control.plan/v2'}, {'action': 'forget'}, {'requested': 1},
                      {'observed': True}, {'attempted': True}, {'pin': 'synthetic'}, {'connectedDevices': 49}, {'kind': 'adapter'}]:
            with self.assertRaises(ValidationError): schema.validate(dict(plan, **patch))
        result = dict(plan, schema='synapse.settings.bluetooth.control.result/v1', status='applied', observed=True, attempted=True, applied=True)
        del result['confirmation']
        schema.validate(result)
        for patch in [{'observed': False}, {'observed': None}, {'confirmation': 'b'*64}, {'applied': False}, {'reason': 'request-failed'}]:
            with self.assertRaises(ValidationError): schema.validate(dict(result, **patch))
        schema.validate(dict(result, status='uncertain', reason='readback-failed', applied=False, observed=None))
        core = (ROOT/'core.c').read_text().split('static int bt_transaction(')[1].split('static int bt_forget_added(')[0]
        for forbidden in ['"Pair"', '"CancelPairing"', '"RegisterAgent"', '"RemoveDevice"', '"Blocked"', '"Discoverable"']:
            self.assertNotIn(forbidden, core)
        self.assertIn('call_bounded(10000000u', core)
        self.assertIn('bt_same(&before, it, &after, fresh)', core)
        self.assertIn('bt_drain(&watch)', core)
        self.assertIn('inhibited: backend.busy || backend.pending || backend.uncertain', (ROOT/'SystemSection.qml').read_text())

    def test_forget_has_its_own_destructive_contract(self):
        from jsonschema import Draft202012Validator, ValidationError
        schema = Draft202012Validator(json.loads((ROOT/'forget.schema.json').read_text()))
        plan = dict(schema='synapse.settings.bluetooth.forget.plan/v1', id='a'*64, action='forget', kind='device',
            label='Fixture', status='planned', reason='none', requested=False, original=True, observed=True,
            connectedDevices=1, attempted=False, applied=False, confirmation='b'*64)
        schema.validate(plan)
        result = dict(plan, schema='synapse.settings.bluetooth.forget.result/v1', status='applied', observed=False, attempted=True, applied=True)
        del result['confirmation']; schema.validate(result)
        for doc in [plan, result]:
            for patch in [{'schema': doc['schema'].replace('/v1', '/v2')}, {'kind': 'adapter'}, {'requested': True},
                          {'original': False}, {'observed': not doc['observed']}, {'connectedDevices': 2}, {'pin': 'synthetic'}]:
                with self.assertRaises(ValidationError): schema.validate(dict(doc, **patch))
        core = (ROOT/'core.c').read_text().split('static int bt_forget(bool')[1].split('static int bt_block(')[0]
        self.assertEqual(core.count('"RemoveDevice"'), 1)
        for forbidden in ['"Disconnect"', '"Pair"', '"CancelPairing"', '"Trusted"', '"Powered"', '"RegisterAgent"']:
            self.assertNotIn(forbidden, core)
        self.assertIn('watch.allow_target_removal = true', core)
        self.assertIn('bt_forget_observe(&before, it, &after)', core)
        self.assertIn('observed == 0', core)
        inventory = Draft202012Validator(json.loads((ROOT/'inventory.schema.json').read_text()))
        row = dict(id='a'*64, kind='device', label='Fixture', state='paired', level=0, writable=False, forgettable=True)
        doc = dict(schema='synapse.settings.system.inventory/v1', domain='bluetooth', available=True, reason='none', revision='b'*64, holds=0, items=[row])
        inventory.validate(doc)
        for patch in [{'forgettable': 'true'}, {'kind': 'adapter'}]:
            with self.assertRaises(ValidationError): inventory.validate(dict(doc, items=[dict(row, **patch)]))

    def test_device_block_contract_is_not_radio_or_legacy_control(self):
        from jsonschema import Draft202012Validator, ValidationError
        validator = Draft202012Validator(json.loads((ROOT/'block.schema.json').read_text()))
        plan = dict(schema='synapse.settings.bluetooth.block.plan/v1', id='a'*64, action='block', kind='device', label='Fixture',
                    status='planned', reason='none', requested=True, original=False, observed=False, connectedDevices=1, attempted=False, applied=False, confirmation='b'*64)
        for requested, action in [(True, 'block'), (False, 'unblock')]:
            p = dict(plan, action=action, requested=requested, original=not requested, observed=not requested)
            validator.validate(p)
            r = dict(p, schema='synapse.settings.bluetooth.block.result/v1', status='applied', observed=requested, attempted=True, applied=True)
            del r['confirmation']; validator.validate(r)
            for doc in [p,r]:
                for patch in [{'schema':doc['schema'].replace('/v1','/v2')},{'action':'radio-on'},{'kind':'adapter'},{'requested':not requested},
                              {'observed':not doc['observed']},{'connectedDevices':2},{'kernelBlocked':True}]:
                    with self.assertRaises(ValidationError): validator.validate(dict(doc, **patch))
            validator.validate(dict(r, status='uncertain', applied=False, reason='request-failed'))
        core = (ROOT/'core.c').read_text().split('static int bt_block(bool')[1].split('int sc_pair_snapshot(')[0]
        self.assertEqual(core.count('"Set"'),1); self.assertEqual(core.count('"Blocked"'),1)
        for forbidden in ['"Pair"','"Disconnect"','"CancelPairing"','"Trusted"','"Powered"','"RemoveDevice"','"RegisterAgent"','allow_target_removal = true']:
            self.assertNotIn(forbidden,core)
        self.assertIn('bt_block_known(&after, fresh)',core)
        self.assertIn('bt_forget_added',core)
        self.assertIn('it->paired || it->blocked', (ROOT/'core.c').read_text())

    def test_scan_has_caller_scoped_cancellation_and_honest_results(self):
        from jsonschema import Draft202012Validator, ValidationError
        validator=Draft202012Validator(json.loads((ROOT/'scan.schema.json').read_text()))
        cancel=Draft202012Validator(json.loads((ROOT/'scan-cancel.schema.json').read_text()))
        cancel.validate({'schema':'synapse.settings.bluetooth.scan.cancel/v1'})
        for doc in [{'schema':'synapse.settings.bluetooth.scan.cancel/v2'}, {'schema':'synapse.settings.bluetooth.scan.cancel/v1','target':'a'*64}]:
            with self.assertRaises(ValidationError): cancel.validate(doc)
        plan=dict(schema='synapse.settings.bluetooth.scan.plan/v1',id='a'*64,label='Fixture',status='planned',reason='none',durationMs=5000,
                  attempted=False,started=False,stopAttempted=False,sessionReleased=False,cancelRequested=False,discovering=True,confirmation='b'*64)
        validator.validate(plan)
        result=dict(plan,schema='synapse.settings.bluetooth.scan.result/v1',status='complete',attempted=True,started=True,stopAttempted=True,sessionReleased=True)
        del result['confirmation']; validator.validate(result)
        validator.validate(dict(result,status='cancelled',reason='cancelled',cancelRequested=True))
        validator.validate(dict(result,status='uncertain',reason='request-failed',sessionReleased=False,discovering=False))
        for doc in [plan,result]:
            for patch in [{'schema':doc['schema'].replace('/v1','/v2')},{'durationMs':5001},{'discovering':0},{'radioStopped':True}]:
                with self.assertRaises(ValidationError): validator.validate(dict(doc,**patch))
        for patch in [{'sessionReleased':False},{'started':False},{'cancelRequested':True},{'reason':'cancelled'}]:
            with self.assertRaises(ValidationError): validator.validate(dict(result,**patch))
        core=(ROOT/'core.c').read_text().split('static int bt_scan(')[1].split('static void usage(')[0]
        self.assertEqual(core.count('"StartDiscovery"'),1); self.assertEqual(core.count('"StopDiscovery"'),1)
        for forbidden in ['"Set"','"RemoveDevice"','"CancelPairing"','"Pair"','"SetDiscoveryFilter"']: self.assertNotIn(forbidden,core)
        self.assertIn('sd_bus_close(bus)',core); self.assertIn('bt_same(&before, it, &check, fresh)',core)
        command=(ROOT/'scan_command.cpp').read_text()
        self.assertIn('scan.cancel/v1',command)
        for forbidden in ['PR_SET_DUMPABLE','RLIMIT_CORE','SBP1']: self.assertNotIn(forbidden,command)
        self.assertIn('onClicked: backend.cancelScan()', (ROOT/'SystemSection.qml').read_text())

    def test_rfkill_has_a_separate_typed_kernel_scope_and_no_global_setter(self):
        from jsonschema import Draft202012Validator, ValidationError
        inv=Draft202012Validator(json.loads((ROOT/'rfkill-inventory.schema.json').read_text()))
        transaction=Draft202012Validator(json.loads((ROOT/'rfkill.schema.json').read_text()))
        row=dict(id='a'*64,label='Fixture radio',softBlocked=True,hardBlocked=False,hardBlockReason='none',unblockAvailable=True,reason='none')
        document=dict(schema='synapse.settings.bluetooth.rfkill.inventory/v1',available=True,reason='none',items=[row])
        inv.validate(document)
        for patch in [{'softBlocked':1},{'hardBlocked':None},{'unblockAvailable':'true'},{'hardBlocked':True},{'softBlocked':False},{'hardBlockReason':'signal'},{'path':'/sys/rfkill'}]:
            with self.assertRaises(ValidationError): inv.validate(dict(document,items=[dict(row,**patch)]))
        for patch in [{'schema':'synapse.settings.bluetooth.rfkill.inventory/v2'},{'available':False},{'items':[]},{'items':[row]*33}]:
            with self.assertRaises(ValidationError): inv.validate(dict(document,**patch))
        plan=dict(schema='synapse.settings.bluetooth.rfkill.plan/v1',id='a'*64,label='Fixture radio',status='planned',reason='none',
                  attempted=False,applied=False,softBlocked=True,hardBlocked=False,hardBlockReason='none',confirmation='b'*64)
        result=dict(plan,schema='synapse.settings.bluetooth.rfkill.result/v1',status='applied',attempted=True,applied=True,softBlocked=False)
        del result['confirmation']
        transaction.validate(plan); transaction.validate(result)
        transaction.validate(dict(result,status='uncertain',reason='request-failed',applied=False))
        transaction.validate(dict(result,status='uncertain',reason='readback-failed',applied=False,softBlocked=None,hardBlocked=None,hardBlockReason='unknown'))
        for doc in [plan,result]:
            for patch in [{'schema':doc['schema'].replace('/v1','/v2')},{'softBlocked':1},{'hardBlocked':True},{'applied':not doc['applied']},{'path':'/dev/rfkill'},{'hardBlockReason':'signal'}]:
                with self.assertRaises(ValidationError): transaction.validate(dict(doc,**patch))
        source=(ROOT/'rfkill.c').read_text()
        for forbidden in ['RFKILL_OP_CHANGE_ALL','RFKILL_TYPE_ALL','RFKILL_IOCTL_NOINPUT','sd_bus','"Powered"','"Blocked"','PR_SET_DUMPABLE','RLIMIT_CORE','system(','popen(']:
            self.assertNotIn(forbidden,source)
        self.assertEqual(source.count('rf_write(c.fd, &request)'),1)
        for required in ['.type = RFKILL_TYPE_BLUETOOTH', '.op = RFKILL_OP_CHANGE', '.soft = 0', 'rf_snapshot(&post, &after)',
                         'RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS | RESOLVE_NO_XDEV','RFKILL_IOCTL_MAX_SIZE, &size','if (write_access && !c->writable)']:
            self.assertIn(required,source)
        bridge=(ROOT/'bridge.cpp').read_text()
        activate=bridge.split('void SystemBackend::setActive(')[1].split('void SystemBackend::refreshRfkill(')[0]
        self.assertNotIn('rfkill',activate.lower())
        self.assertIn('onClicked: backend.refreshRfkill()', (ROOT/'SystemSection.qml').read_text())

    def test_outputs_are_explicit_read_only_separate_and_schema_checked(self):
        import hashlib
        from jsonschema import Draft202012Validator, ValidationError
        validator=Draft202012Validator(json.loads((ROOT/'outputs.schema.json').read_text()))
        mode=dict(id='b'*64,width=1920,height=1080,refreshMilliHz=None,preferred=True)
        row=dict(id='a'*64,label='DP-1',enabled=True,currentModeId='b'*64,x=-1920,y=0,transform=0,scale256=320,adaptiveSync=None,modes=[mode])
        doc=dict(schema='synapse.settings.display.outputs.inventory/v1',available=True,reason='none',protocolVersion=1,items=[row]);validator.validate(doc)
        validator.validate(dict(doc,items=[dict(row,currentModeId=None,x=None,y=None,scale256=None,transform=None,modes=[dict(mode,width=None,height=None)])]))
        for patch in [{'schema':doc['schema'].replace('/v1','/v2')},{'available':1},{'protocolVersion':0},{'items':[]},{'applyAvailable':True}]:
            with self.assertRaises(ValidationError):validator.validate(dict(doc,**patch))
        for patch in [{'enabled':1},{'enabled':False},{'label':'../escape'},{'y':None},{'scale256':0},{'transform':8},{'adaptiveSync':True},{'rawSerial':'private'}]:
            with self.assertRaises(ValidationError):validator.validate(dict(doc,items=[dict(row,**patch)]))
        source=(ROOT/'outputs.c').read_text()
        for forbidden in ['create_configuration(', 'configuration_head', 'configuration_v1_test(', 'configuration_v1_apply(', 'sd_bus', 'system(', 'popen(', 'PR_SET_DUMPABLE', 'RFKILL_']:
            self.assertNotIn(forbidden,source)
        for required in ['wl_display_connect_to_fd', 'SO_PEERCRED', 'AT_SYMLINK_NOFOLLOW', 'wl_display_prepare_read', 'wl_display_set_max_buffer_size', '/nonexistent']:
            self.assertIn(required,source)
        bridge=(ROOT/'bridge.cpp').read_text();activate=bridge.split('void SystemBackend::setActive(')[1].split('void SystemBackend::refreshOutputs(')[0]
        self.assertNotIn('outputs-inventory',activate)
        self.assertIn('onClicked: backend.refreshOutputs()', (ROOT/'SystemSection.qml').read_text())
        self.assertEqual(hashlib.sha256((ROOT/'protocols/wlr-output-management-unstable-v1.xml').read_bytes()).hexdigest(),
                         '890594ae68d47a441d47f34497e8e515f88de452b04615487ce97683c03ea9e1')
        command=(ROOT/'outputs_command.cpp').read_text()
        for forbidden in ['GuiActivation','SBP1','PR_SET_DUMPABLE','startDetached']:self.assertNotIn(forbidden,command)
        self.assertIn('QStringLiteral("outputs-inventory")',command)

    def test_power_provider_scope_is_not_a_new_policy_daemon(self):
        import jsonschema
        core = (ROOT / 'power.c').read_text()
        for literal in ['GetNameOwner', 'GetConnectionUnixUser', 'GetAll', 'BatteryAware', 'ActiveProfileHolds', 'PerformanceDegraded',
                        'sd_bus_message_set_auto_start(m, 0)', 'sd_bus_message_set_allow_interactive_authorization(m, 0)',
                        'unix:path=/run/dbus/system_bus_socket', 'unix:path=/nonexistent', 'profile-held', 'readback-mismatch']:
            self.assertIn(literal, core)
        for literal in ['StartServiceByName', 'StartUnit', 'StopUnit', 'ReleaseProfile', 'HoldProfile', 'SetActionEnabled', 'system(', 'popen(',
                        'sd_bus_open_system', '/sys/', 'PR_SET_DUMPABLE', 'SBP1']:
            self.assertNotIn(literal, core)
        self.assertEqual(core.count('PATH, PROPS, "Set"'), 1)
        self.assertIn('replied && stable && observed_known && observed == requested', core)
        self.assertIn('!strcmp(before.active, after.active) && after.holds == 0', core)
        bridge = (ROOT / 'bridge.cpp').read_text()
        self.assertNotIn('refreshPower', bridge.split('void SystemBackend::setActive')[1].split('void SystemBackend::refresh()')[0])
        inv = json.loads((ROOT / 'power-provider.schema.json').read_text())
        row = dict(schema='synapse.settings.power.provider.inventory/v1', available=True, reason='none', id='a'*64,
                   activeProfile='balanced', holds=0, degradation='none', batteryAware=False)
        jsonschema.validate(row, inv)
        for field, value in [('schema', 'other/v2'), ('holds', True), ('batteryAware', 1), ('degradation', 'unfiltered'), ('id', ''), ('available', False)]:
            bad = dict(row); bad[field] = value
            with self.assertRaises(jsonschema.ValidationError): jsonschema.validate(bad, inv)
        tx = json.loads((ROOT / 'power-battery.schema.json').read_text())
        result = dict(schema='synapse.settings.power.battery.result/v1', id='a'*64, requested=True, original=False, observed=True,
                      status='applied', reason='none', attempted=True, applied=True)
        jsonschema.validate(result, tx)
        for field, value in [('attempted', False), ('original', True), ('observed', False), ('confirmation', 'b'*64), ('requested', 1)]:
            bad = dict(result); bad[field] = value
            with self.assertRaises(jsonschema.ValidationError): jsonschema.validate(bad, tx)

    def test_pairing_json_schemas_reject_secrets_and_unknown_major(self):
        from jsonschema import Draft202012Validator, ValidationError
        pair_schema = Draft202012Validator(json.loads((ROOT/'pairing.schema.json').read_text()))
        prompt_schema = Draft202012Validator(json.loads((ROOT/'prompt.schema.json').read_text()))
        prompt = {'schema': 'synapse.settings.bluetooth.prompt/v1', 'kind': 'pin', 'entered': 0}
        plan = {'schema': 'synapse.settings.bluetooth.pair.plan/v1', 'id': 'a'*64, 'label': 'Fixture',
            'status': 'planned', 'reason': 'none', 'attempted': False, 'pairedObserved': False, 'confirmation': 'b'*64}
        result = dict(plan, schema='synapse.settings.bluetooth.pair.result/v1', status='paired', attempted=True, pairedObserved=True)
        del result['confirmation']
        for validator, doc in [(prompt_schema, prompt), (pair_schema, plan), (pair_schema, result)]:
            validator.validate(doc)
            for patch in [{'pin': 'synthetic'}, {'passkey': 123456}, {'schema': doc['schema'].replace('/v1', '/v2')}]:
                with self.assertRaises(ValidationError): validator.validate(dict(doc, **patch))
        with self.assertRaises(ValidationError): pair_schema.validate(dict(result, pairedObserved=False))
        with self.assertRaises(ValidationError): pair_schema.validate(dict(plan, attempted=True))
        with self.assertRaises(ValidationError): prompt_schema.validate(dict(prompt, entered=1))

if __name__ == '__main__':
    unittest.main(verbosity=2)
