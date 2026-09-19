#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""Synthetic UPower only; no host service, battery, sysfs or compositor."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import threading
import unittest
from gi.repository import Gio, GLib
import jsonschema

ROOT=Path(__file__).resolve().parent
SCHEMA=json.loads((ROOT/'batteries.schema.json').read_bytes())
UP='org.freedesktop.UPower'; PATH='/org/freedesktop/UPower'; PROPS='org.freedesktop.DBus.Properties'; DEVICE=UP+'.Device'
A=PATH+'/devices/cell_A';B=PATH+'/devices/cell_B';AGG=PATH+'/devices/DisplayDevice'
CORE='';PUBLIC=False
XML=f'''<node><interface name="{UP}">
<method name="EnumerateDevices"><arg type="ao" direction="out"/></method>
<method name="GetDisplayDevice"><arg type="o" direction="out"/></method>
<signal name="DeviceAdded"><arg type="o"/></signal><signal name="DeviceRemoved"><arg type="o"/></signal>
</interface><interface name="{PROPS}">
<method name="GetAll"><arg type="s" direction="in"/><arg type="a{{sv}}" direction="out"/></method>
<signal name="PropertiesChanged"><arg type="s"/><arg type="a{{sv}}"/><arg type="as"/></signal>
</interface></node>'''
def V(t,v):return GLib.Variant(t,v)
class Fixture:
    def __init__(self):
        self.address=os.environ['DBUS_SESSION_BUS_ADDRESS'];assert self.address.startswith('unix:')
        self.bus=Gio.DBusConnection.new_for_address_sync(self.address,Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT|Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION,None,None)
        self.name(True);self.reg=[];node=Gio.DBusNodeInfo.new_for_xml(XML)
        self.reg.append(self.bus.register_object(PATH,node.interfaces[0],self.method,None,None))
        self.reg.append(self.bus.register_object(PATH,node.interfaces[1],self.method,None,None))
        self.extra=[PATH+f'/devices/extra_{i:02}' for i in range(65)]
        for path in [A,B,AGG,PATH+'/devices/mains',PATH+'/devices/mouse',PATH+'/devices/ups',*self.extra]:
            self.reg.append(self.bus.register_object(path,node.interfaces[1],self.method,None,None))
        self.reset();self.loop=GLib.MainLoop();self.thread=threading.Thread(target=self.loop.run,daemon=True);self.thread.start()
    def name(self,own):
        self.bus.call_sync('org.freedesktop.DBus','/org/freedesktop/DBus','org.freedesktop.DBus','RequestName' if own else 'ReleaseName',
            V('(su)',(UP,0)) if own else V('(s)',(UP,)),None,Gio.DBusCallFlags.NONE,1000,None)
    def reset(self):self.mode='normal';self.calls=[];self.errors=[];self.enums=0;self.pending=[];self.patch={};self.omit=[]
    def close(self):
        for reg in self.reg:self.bus.unregister_object(reg)
        self.bus.close_sync(None);self.loop.quit();self.thread.join(timeout=2);assert not self.thread.is_alive()
    def paths(self):
        if self.mode=='empty':return []
        if self.mode=='many-devices':return self.extra
        if self.mode=='many-batteries':return self.extra[:9]
        if self.mode=='eight':return self.extra[:8]
        paths=[A,B,PATH+'/devices/mains',PATH+'/devices/mouse',PATH+'/devices/ups',AGG]
        if self.mode=='one':paths.remove(B)
        if self.mode=='duplicate':paths.append(A)
        if self.mode=='foreign-path':paths.append('/other/device')
        if self.mode=='silent-drift' and self.enums>=2:paths.remove(B)
        if self.mode=='reordered' and self.enums%2==0:paths.reverse()
        return paths
    def data(self,path):
        if path==PATH:return {} if self.mode=='unknown-ac' else {'OnBattery':V('s','yes') if self.mode=='bad-ac' else V('b',self.mode!='ac')}
        d=dict(Type=V('u',2),PowerSupply=V('b',True),IsPresent=V('b',True),State=V('u',2),UpdateTime=V('t',1700000000),Percentage=V('d',54.125),
            Energy=V('d',27.0625),EnergyFull=V('d',50),EnergyFullDesign=V('d',60),Capacity=V('d',83.333),EnergyRate=V('d',-8.25),ChargeCycles=V('i',120),
            TimeToEmpty=V('x',11809),TimeToFull=V('x',999),ChargeThresholdSupported=V('b',True),ChargeThresholdEnabled=V('b',False),
            ChargeStartThreshold=V('u',75),ChargeEndThreshold=V('u',80),ChargeThresholdSettingsSupported=V('u',3),
            Serial=V('s','PRIVATE-SERIAL-9876'),Vendor=V('s','PRIVATE-VENDOR'),Model=V('s','PRIVATE-MODEL'),NativePath=V('s','/sys/PRIVATE'))
        if path==B:d.update(State=V('u',1),Percentage=V('d',40),EnergyRate=V('d',12),TimeToFull=V('x',5000))
        if path.endswith('/mains'):d.update(Type=V('u',1))
        if path.endswith('/mouse'):d.update(PowerSupply=V('b',False))
        if path.endswith('/ups'):d.update(Type=V('u',3))
        if path==A or path in self.extra:
            if self.mode=='absent':d['IsPresent']=V('b',False)
            if self.mode=='unknown':d={k:v for k,v in d.items() if k in ['Type','PowerSupply','IsPresent']}
            if self.mode=='legacy':
                for k in list(d):
                    if k.startswith('Charge') and k!='ChargeCycles':d.pop(k)
            if self.mode in ['unsupported','supported-zero']:
                d.update(ChargeThresholdSupported=V('b',self.mode=='supported-zero'),ChargeThresholdEnabled=V('b',False),
                    ChargeStartThreshold=V('u',0),ChargeEndThreshold=V('u',0),ChargeThresholdSettingsSupported=V('u',3 if self.mode=='supported-zero' else 0))
            if self.mode=='unsupported-retained':d.update(ChargeThresholdSupported=V('b',False),ChargeThresholdEnabled=V('b',True))
            if self.mode=='support-unknown-limits':d.pop('ChargeThresholdSupported');d['ChargeThresholdEnabled']=V('b',True)
            if self.mode=='firmware':d.update(ChargeThresholdSettingsSupported=V('u',4),ChargeStartThreshold=V('u',4294967295),ChargeEndThreshold=V('u',4294967295))
            if self.mode=='many-properties':d.update({f'extra{i}':V('s','x') for i in range(65)})
            if self.mode=='long-metadata':d['Serial']=V('s','x'*513)
            d.update(self.patch)
            for k in self.omit:d.pop(k,None)
        return d
    def method(self,_bus,_sender,path,iface,method,args,invocation):
        flags=int(invocation.get_message().get_flags())
        if not flags&int(Gio.DBusMessageFlags.NO_AUTO_START) or flags&int(Gio.DBusMessageFlags.ALLOW_INTERACTIVE_AUTHORIZATION):self.errors.append('unsafe-flags')
        if invocation.get_message().get_destination()!=self.bus.get_unique_name():self.errors.append('not-unique-owner')
        self.calls.append([method,path])
        if self.mode=='timeout':self.pending.append(invocation);return
        if method=='EnumerateDevices':
            assert iface==UP and path==PATH;self.enums+=1;invocation.return_value(V('(ao)',(self.paths(),)));return
        if method=='GetDisplayDevice':
            assert iface==UP and path==PATH;invocation.return_value(V('(o)',(AGG,)));return
        assert method=='GetAll' and iface==PROPS and args.unpack()==(UP if path==PATH else DEVICE,)
        if path==A:
            if self.mode in ['changed','sandwich']:
                self.bus.emit_signal(None,A,PROPS,'PropertiesChanged',V('(sa{sv}as)',(DEVICE,{'Percentage':V('d',12)},[])))
                if self.mode=='sandwich':self.bus.emit_signal(None,A,PROPS,'PropertiesChanged',V('(sa{sv}as)',(DEVICE,{'Percentage':V('d',54.125)},[])))
            if self.mode in ['added','removed']:
                self.bus.emit_signal(None,PATH,UP,'DeviceAdded' if self.mode=='added' else 'DeviceRemoved',V('(o)',(B,)))
            if self.mode=='owner-loss':self.name(False)
        invocation.return_value(V('(a{sv})',(self.data(path),)))
class BatteriesTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):cls.f=Fixture()
    @classmethod
    def tearDownClass(cls):cls.f.close()
    def setUp(self):self.f.reset();self.f.name(True)
    def env(self,locale='en_US'):
        env=dict(PATH='/usr/bin',LC_ALL=locale+'.UTF-8',LANG=locale+'.UTF-8',SYNAPSE_SYSTEM_TEST_BUS=self.f.address,
                 SYNAPSE_SYSTEM_TEST_OUTPUT_ROOT='/nonexistent',SYNAPSE_SYSTEM_TEST_RFKILL_ROOT='/nonexistent',SYNAPSE_SYSTEM_TEST_BACKLIGHT='/nonexistent')
        for key in ['LD_LIBRARY_PATH','ASAN_OPTIONS','UBSAN_OPTIONS','LSAN_OPTIONS']:
            if key in os.environ:env[key]=os.environ[key]
        return env
    def run_core(self,code=0,locale='en_US',text=False):
        r=subprocess.run([CORE]+(['system'] if PUBLIC else [])+['power','batteries-inventory','--format','text' if text else 'json'],env=self.env(locale),capture_output=True,timeout=14)
        self.assertEqual(r.returncode,code,r.stderr.decode());self.assertEqual(r.stderr,b'');self.assertLessEqual(len(r.stdout),131072)
        self.assertFalse(self.f.errors);self.assertNotIn(b'PRIVATE',r.stdout);self.assertNotIn(self.f.address.encode(),r.stdout);self.assertNotIn(PATH.encode(),r.stdout)
        if text:return r.stdout
        d=json.loads(r.stdout);jsonschema.validate(d,SCHEMA);return d
    def test_two_batteries_not_aggregate_ups_or_peripheral(self):
        d=self.run_core();self.assertTrue(d['available']);self.assertTrue(d['onBattery']);self.assertEqual(len(d['items']),2)
        a,b=d['items'];self.assertNotEqual(a['id'],b['id']);self.assertEqual(a['percentageMilliPercent'],54125);self.assertEqual(a['energyMilliWh'],27063)
        self.assertEqual(a['healthMilliPercent'],83333);self.assertEqual(a['rateMilliW'],8250);self.assertEqual(b['rateMilliW'],12000)
        self.assertIsNone(a['timeToFullSeconds']);self.assertIsNone(b['timeToEmptySeconds']);self.assertNotIn(['GetAll',AGG],self.f.calls)
    def test_no_mutations_or_activation_and_private_metadata(self):
        self.run_core();self.assertEqual(set(c[0] for c in self.f.calls),{'GetAll','EnumerateDevices','GetDisplayDevice'});self.assertFalse(self.f.errors)
    def test_absent_does_not_publish_cached_measurements(self):
        self.f.mode='absent';row=self.run_core()['items'][0];self.assertFalse(row['present']);self.assertEqual(row['state'],'unknown')
        self.assertTrue(all(v is None for k,v in row.items() if k not in ['id','present','state']))
    def test_missing_optional_and_legacy_thresholds_unknown(self):
        self.f.mode='unknown';a=self.run_core()['items'][0];self.assertEqual(a['state'],'unknown');self.assertIsNone(a['percentageMilliPercent']);self.assertIsNone(a['thresholdSupported'])
        self.f.mode='legacy';a=self.run_core()['items'][0];self.assertIsNone(a['thresholdEnabled']);self.assertEqual(a['cycles'],120)
    def test_provider_empty_and_ac_unknown_are_distinct(self):
        self.f.mode='empty';d=self.run_core();self.assertTrue(d['available']);self.assertEqual(d['items'],[])
        self.f.mode='unknown-ac';self.assertIsNone(self.run_core()['onBattery'])
        self.f.mode='ac';self.assertFalse(self.run_core()['onBattery'])
    def test_unknown_sentinels_and_future_enums(self):
        self.f.patch=dict(ChargeCycles=V('i',-1),TimeToEmpty=V('x',0),UpdateTime=V('t',0),Capacity=V('d',0),EnergyFullDesign=V('d',0),ChargeStartThreshold=V('u',4294967295),ChargeThresholdSettingsSupported=V('u',8),State=V('u',99))
        a=self.run_core()['items'][0];self.assertEqual(a['state'],'unknown')
        for k in ['cycles','timeToEmptySeconds','updatedAt','healthMilliPercent','designMilliWh','thresholdStartPercent','thresholdSettings','rateMilliW']:self.assertIsNone(a[k],k)
    def test_support_flags_do_not_reinterpret_raw_thresholds(self):
        for mode in ['unsupported','unsupported-retained','support-unknown-limits','supported-zero','firmware']:
            with self.subTest(mode=mode):
                self.f.mode=mode;a,b=self.run_core()['items']
                self.assertTrue(b['thresholdSupported']);self.assertEqual(b['thresholdStartPercent'],75);self.assertEqual(b['thresholdEndPercent'],80)
                if mode in ['unsupported','supported-zero']:
                    self.assertEqual(a['thresholdSupported'],mode=='supported-zero');self.assertEqual(a['thresholdStartPercent'],0);self.assertEqual(a['thresholdEndPercent'],0)
                if mode=='unsupported-retained':self.assertFalse(a['thresholdSupported']);self.assertTrue(a['thresholdEnabled']);self.assertEqual(a['thresholdEndPercent'],80)
                if mode=='support-unknown-limits':self.assertIsNone(a['thresholdSupported']);self.assertEqual(a['thresholdStartPercent'],75)
                if mode=='firmware':self.assertTrue(a['thresholdSupported']);self.assertIsNone(a['thresholdStartPercent']);self.assertIsNone(a['thresholdEndPercent'])
    def test_firmware_protection_without_fixed_percentages(self):
        self.f.patch=dict(ChargeThresholdSettingsSupported=V('u',4),ChargeThresholdEnabled=V('b',True),ChargeStartThreshold=V('u',4294967295),ChargeEndThreshold=V('u',4294967295))
        a=self.run_core()['items'][0];self.assertTrue(a['thresholdSupported']);self.assertTrue(a['thresholdEnabled']);self.assertEqual(a['thresholdSettings'],4)
        self.assertIsNone(a['thresholdStartPercent']);self.assertIsNone(a['thresholdEndPercent'])
    def test_timestamps_are_provider_data_not_freshness_claims(self):
        for epoch in [253402300799,1700000000,1]:
            self.f.patch={'UpdateTime':V('t',epoch)};a=self.run_core()['items'][0];self.assertEqual(a['updatedAt'],epoch)
            self.assertNotIn('fresh',a);self.assertNotIn('fault',a)
    def test_zero_is_not_always_unknown(self):
        self.f.patch=dict(Percentage=V('d',0),Energy=V('d',0),ChargeStartThreshold=V('u',0),ChargeThresholdEnabled=V('b',False),ChargeCycles=V('i',0))
        a=self.run_core()['items'][0];self.assertEqual(a['percentageMilliPercent'],0);self.assertEqual(a['energyMilliWh'],0);self.assertEqual(a['thresholdStartPercent'],0);self.assertFalse(a['thresholdEnabled']);self.assertIsNone(a['cycles'])
    def test_numeric_types_nonfinite_and_bounds(self):
        for key,val in [('Percentage',V('s','40')),('Percentage',V('d',101)),('Percentage',V('d',float('nan'))),('EnergyRate',V('d',float('inf'))),('Energy',V('d',-1)),('TimeToFull',V('x',-1)),('ChargeCycles',V('i',-2)),('ChargeEndThreshold',V('u',101)),('IsPresent',V('u',1))]:
            with self.subTest(key=key,value=str(val)):
                self.f.patch={key:val};d=self.run_core(3);self.assertEqual(d['reason'],'protocol-error');self.assertEqual(d['items'],[])
    def test_missing_required_classification_fails_closed(self):
        for key in ['Type','PowerSupply','IsPresent']:
            self.f.omit=[key];self.assertEqual(self.run_core(3)['reason'],'protocol-error')
    def test_device_paths_and_limits(self):
        for mode in ['duplicate','foreign-path','many-devices','many-batteries','many-properties','long-metadata']:
            self.f.mode=mode;d=self.run_core(3);self.assertEqual(d['items'],[]);self.assertIsNone(d['onBattery'])
        self.f.mode='eight';self.assertEqual(len(self.run_core()['items']),8)
    def test_hotplug_and_intermediate_events_no_partial_result(self):
        for mode in ['changed','sandwich','added','removed','silent-drift']:
            self.f.reset();self.f.mode=mode;d=self.run_core(3);self.assertEqual(d['reason'],'state-conflict');self.assertEqual(d['items'],[])
    def test_reordered_enumeration_is_not_hotplug(self):
        self.f.mode='reordered';self.assertEqual(len(self.run_core()['items']),2)
    def test_timeout_and_wrong_root_property(self):
        self.f.mode='timeout';self.assertEqual(self.run_core(3)['reason'],'timeout')
        self.f.mode='bad-ac';self.assertEqual(self.run_core(3)['reason'],'protocol-error')
    def test_test_build_missing_bus_never_falls_back(self):
        for v in [None,'']:
            env=self.env();env.pop('SYNAPSE_SYSTEM_TEST_BUS');
            if v is not None:env['SYNAPSE_SYSTEM_TEST_BUS']=v
            r=subprocess.run([CORE]+(['system'] if PUBLIC else [])+['power','batteries-inventory','--format','json'],env=env,capture_output=True,timeout=4)
            self.assertEqual(r.returncode,3);self.assertEqual(r.stderr,b'');self.assertEqual(json.loads(r.stdout)['reason'],'provider-unavailable')
    def test_all_64_locales_have_identical_machine_and_text_output(self):
        j=self.run_core();t=self.run_core(text=True);locales=sorted((ROOT/'i18n').glob('*.ts'));self.assertEqual(len(locales),64)
        for locale in locales:self.assertEqual(self.run_core(locale=locale.stem),j);self.assertEqual(self.run_core(locale=locale.stem,text=True),t)
    def test_strict_readonly_cli(self):
        for args in [['power','batteries-inventory','--json'],['power','batteries-inventory','--confirm','a'*64],['power','batteries-inventory','--bus','x'],['power','batteries-inventory','--format','yaml'],['power','batteries-inventory','--format','json','--format','text'],['power','batteries-apply'],['power','batteries-plan'],['bluetooth','batteries-inventory'],['display','batteries-inventory']]:
            r=subprocess.run([CORE]+(['system'] if PUBLIC else [])+args,env=self.env(),capture_output=True,timeout=4);self.assertEqual(r.returncode,2);self.assertEqual(r.stdout,b'')
        self.assertEqual(self.f.calls,[])
    def test_z_owner_loss_and_absence(self):
        self.f.mode='owner-loss';d=self.run_core(3);self.assertEqual(d['items'],[])
        self.f.mode='normal';self.assertEqual(self.run_core(3)['reason'],'provider-unavailable')
if __name__=='__main__':
    p=argparse.ArgumentParser();p.add_argument('--core',required=True);p.add_argument('--public',action='store_true');a=p.parse_args();CORE=str(Path(a.core).resolve());PUBLIC=a.public
    unittest.main(argv=['test-batteries'],verbosity=2)
