#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""Private D-Bus provider model only. No host bus, UPower, driver or policy probe."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import threading
import unittest
from gi.repository import Gio, GLib
import jsonschema

PPD='org.freedesktop.UPower.PowerProfiles'; PATH='/org/freedesktop/UPower/PowerProfiles'; PROPS='org.freedesktop.DBus.Properties'
ROOT=Path(__file__).resolve().parent
INVENTORY=json.loads((ROOT/'power-provider.schema.json').read_text()); TRANSACTION=json.loads((ROOT/'power-battery.schema.json').read_text())
CORE=''; PUBLIC=False
XML=f'''<node><interface name="{PROPS}">
<method name="Get"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="v" direction="out"/></method>
<method name="GetAll"><arg type="s" direction="in"/><arg type="a{{sv}}" direction="out"/></method>
<method name="Set"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="v" direction="in"/></method>
<signal name="PropertiesChanged"><arg type="s"/><arg type="a{{sv}}"/><arg type="as"/></signal>
</interface></node>'''
def S(s):return GLib.Variant('s',s)
def B(b):return GLib.Variant('b',b)
class Fixture:
    def __init__(self):
        self.address=os.environ['DBUS_SESSION_BUS_ADDRESS']
        assert self.address.startswith('unix:')
        self.bus=Gio.DBusConnection.new_for_address_sync(self.address,Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT|Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION,None,None)
        self.bus.call_sync('org.freedesktop.DBus','/org/freedesktop/DBus','org.freedesktop.DBus','RequestName',GLib.Variant('(su)',(PPD,0)),GLib.VariantType('(u)'),Gio.DBusCallFlags.NONE,1000,None)
        self.id=self.bus.register_object(PATH,Gio.DBusNodeInfo.new_for_xml(XML).interfaces[0],self.method,None,None)
        self.loop=GLib.MainLoop();self.thread=threading.Thread(target=self.loop.run,daemon=True);self.thread.start();self.reset()
    def reset(self):
        self.battery=False;self.active='balanced';self.holds=0;self.degraded='';self.mode='normal';self.snapshots=0;self.calls=[];self.pending=[]
    def changed(self,values,invalid=()):self.bus.emit_signal(None,PATH,PROPS,'PropertiesChanged',GLib.Variant('(sa{sv}as)',(PPD,values,list(invalid))))
    def data(self):
        d={'ActiveProfile':S(self.active),'Profiles':GLib.Variant('aa{sv}',[{'Profile':S(p),'CpuDriver':S('fixture-driver')} for p in ['power-saver','balanced','performance']]),
           'ActiveProfileHolds':GLib.Variant('aa{sv}',[{'Profile':S('performance'),'ApplicationId':S('PRIVATE-APP'),'Reason':S('PRIVATE-HOLD-REASON')} for _ in range(self.holds)]),
           'PerformanceDegraded':S(self.degraded),'Version':S('0.30'),'BatteryAware':B(self.battery),
           'ActionsInfo':GLib.Variant('aa{sv}',[{'Action':S('fixture-action'),'Description':S('PRIVATE-ACTION-DESCRIPTION'),'Enabled':B(True)}])}
        if self.mode=='legacy':d.pop('BatteryAware')
        if self.mode=='unknown-holds':d.pop('ActiveProfileHolds')
        if self.mode=='unknown-degradation':d.pop('PerformanceDegraded')
        if self.mode=='bad-bool':d['BatteryAware']=S('true')
        if self.mode=='bad-profile':d['ActiveProfile']=S('turbo')
        if self.mode=='duplicate-profile':d['Profiles']=GLib.Variant('aa{sv}',[{'Profile':S('balanced')},{'Profile':S('balanced')}])
        if self.mode=='extra-long':d['Private']=S('x'*513)
        if self.mode=='many-properties':d.update({f'extra-{i}':S('x') for i in range(33)})
        if self.mode=='many-holds':d['ActiveProfileHolds']=GLib.Variant('aa{sv}',[{}]*33)
        if self.mode=='driver-drift':d['Profiles']=GLib.Variant('aa{sv}',[{'Profile':S(p),'CpuDriver':S('changed')} for p in ['balanced']])
        return d
    def release(self):
        self.bus.call_sync('org.freedesktop.DBus','/org/freedesktop/DBus','org.freedesktop.DBus','ReleaseName',GLib.Variant('(s)',(PPD,)),None,Gio.DBusCallFlags.NONE,1000,None)
    def method(self,_bus,_sender,_path,_interface,method,args,invocation):
        if method=='Get':
            iface,key=args.unpack();assert iface==PPD
            data=self.data()
            if key not in data:invocation.return_dbus_error('org.freedesktop.DBus.Error.UnknownProperty','Unsupported');return
            invocation.return_value(GLib.Variant('(v)',(data[key],)));return
        if method=='GetAll':
            assert args.unpack()==(PPD,)
            self.snapshots+=1
            if self.mode=='get-timeout':self.pending.append(invocation);return
            if self.mode in ['drift','sandwich'] and self.snapshots==2:
                self.changed({'ActiveProfile':S('performance')})
                if self.mode=='drift':self.active='performance'
                else:self.changed({'ActiveProfile':S(self.active)})
            invocation.return_value(GLib.Variant('(a{sv})',(self.data(),)));return
        assert method=='Set'
        iface,key,value=args.unpack();assert iface==PPD and key=='BatteryAware' and type(value) is bool
        self.calls.append([method,key,value])
        if self.mode=='denied':invocation.return_dbus_error('org.freedesktop.DBus.Error.AccessDenied','Fixture denied');return
        if self.mode in ['set-timeout','late-timeout']:
            if self.mode=='late-timeout':self.battery=value
            self.pending.append(invocation);return
        if self.mode!='ignored':self.battery=value
        if self.mode=='hold-race':
            self.holds=1;self.changed({'ActiveProfileHolds':self.data()['ActiveProfileHolds']});self.holds=0
        if self.mode=='active-after':self.active='performance'
        if self.mode=='owner-after':self.release()
        if self.mode=='topology-after':self.mode='driver-drift'
        self.changed({'BatteryAware':B(self.battery),'ActiveProfileHolds':self.data()['ActiveProfileHolds']})
        if self.mode=='late-error':invocation.return_dbus_error('org.freedesktop.DBus.Error.Failed','Fixture late error');return
        invocation.return_value(GLib.Variant('()',()))
    def close(self):
        self.bus.unregister_object(self.id);self.bus.close_sync(None);self.loop.quit();self.thread.join(timeout=2)
class PowerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):cls.f=Fixture()
    @classmethod
    def tearDownClass(cls):cls.f.close()
    def setUp(self):self.f.reset()
    def run_core(self,*args,code=0,locale='en_US',text=False):
        env={'PATH':'/usr/bin','LANG':locale+'.UTF-8','LC_ALL':locale+'.UTF-8','SYNAPSE_SYSTEM_TEST_BUS':self.f.address,
             'SYNAPSE_SYSTEM_TEST_OUTPUT_ROOT':'/nonexistent','SYNAPSE_SYSTEM_TEST_RFKILL_ROOT':'/nonexistent','SYNAPSE_SYSTEM_TEST_BACKLIGHT':'/nonexistent'}
        for key in ['LD_LIBRARY_PATH','ASAN_OPTIONS','UBSAN_OPTIONS','LSAN_OPTIONS']:
            if key in os.environ:env[key]=os.environ[key]
        argv=[CORE]+(['system'] if PUBLIC else [])+['power',*args,'--format','text' if text else 'json']
        p=subprocess.run(argv,env=env,capture_output=True,timeout=14)
        self.assertEqual(p.returncode,code,p.stderr.decode());self.assertEqual(p.stderr,b'');self.assertLessEqual(len(p.stdout),131072)
        self.assertNotIn(b'PRIVATE',p.stdout);self.assertNotIn(self.f.address.encode(),p.stdout)
        if text:return p.stdout
        d=json.loads(p.stdout);jsonschema.validate(d,INVENTORY if args[0]=='provider-inventory' else TRANSACTION);return d
    def plan(self,action='enable'):
        i=self.run_core('provider-inventory');return self.run_core('battery-plan',i['id'],action)
    def apply(self,p,action='enable',code=0):return self.run_core('battery-apply',p['id'],action,'--confirm',p['confirmation'],code=code)
    def test_inventory_readonly_and_legacy_unknown(self):
        i=self.run_core('provider-inventory');self.assertFalse(i['batteryAware']);self.assertEqual(i['holds'],0);self.assertEqual(self.f.calls,[])
        for mode,key in [('legacy','batteryAware'),('unknown-holds','holds')]:
            self.f.mode=mode;i=self.run_core('provider-inventory');self.assertIsNone(i[key])
            self.run_core('battery-plan',i['id'],'enable',code=3);self.assertEqual(self.f.calls,[])
    def test_degradation_projection_redacted(self):
        for raw,want in [('', 'none'),('lap-detected','lap-detected'),('high-operating-temperature','high-operating-temperature'),('PRIVATE-OTHER','other')]:
            self.f.degraded=raw;self.assertEqual(self.run_core('provider-inventory')['degradation'],want)
        self.f.mode='unknown-degradation';self.assertEqual(self.run_core('provider-inventory')['degradation'],'unknown')
    def test_enable_disable_one_set_and_readback(self):
        for action in ['enable','disable']:
            p=self.plan(action);self.assertEqual(self.f.calls,[])
            d=self.apply(p,action);self.assertTrue(d['applied']);self.assertEqual(d['observed'],action=='enable')
            self.assertEqual(self.f.calls,[['Set','BatteryAware',action=='enable']]);self.f.calls=[]
    def test_holds_never_released_by_candidate(self):
        self.f.holds=1;i=self.run_core('provider-inventory');self.assertEqual(i['holds'],1)
        self.assertEqual(self.run_core('battery-plan',i['id'],'enable',code=3)['reason'],'profile-held');self.assertEqual(self.f.calls,[])
    def test_confirmation_family_identity_and_state_drift(self):
        p=self.plan()
        for change in ['token','id','holds','active','topology']:
            self.f.reset();plan=dict(p)
            if change=='token':plan['confirmation']='b'*64
            if change=='id':plan['id']='b'*64
            if change=='holds':self.f.holds=1
            if change=='active':self.f.active='performance'
            if change=='topology':self.f.mode='driver-drift'
            self.apply(plan,code=3 if change=='holds' else 4);self.assertEqual(self.f.calls,[])
    def test_already_set_no_write(self):
        p=self.plan();self.apply(p);self.f.calls=[]
        i=self.run_core('provider-inventory');self.assertEqual(self.run_core('battery-plan',i['id'],'enable',code=4)['reason'],'already-set')
        self.apply(p,code=4);self.assertEqual(self.f.calls,[])
    def test_snapshot_changes_and_intermediate_events(self):
        for mode in ['drift','sandwich']:
            self.f.reset();self.f.mode=mode
            self.assertEqual(self.run_core('provider-inventory',code=3)['reason'],'state-conflict');self.assertEqual(self.f.calls,[])
    def test_malformed_and_limits_no_partial_result(self):
        for mode in ['bad-bool','bad-profile','duplicate-profile','extra-long','many-properties','many-holds']:
            with self.subTest(mode=mode):
                self.f.mode=mode;i=self.run_core('provider-inventory',code=3);self.assertFalse(i['available']);self.assertEqual(i['id'],'');self.assertEqual(self.f.calls,[])
    def test_error_after_attempt_is_uncertain_even_if_observed(self):
        for mode in ['denied','ignored','late-error','set-timeout','late-timeout']:
            with self.subTest(mode=mode):
                self.f.reset();p=self.plan();self.f.mode=mode;d=self.apply(p,code=1)
                self.assertEqual(d['status'],'uncertain');self.assertTrue(d['attempted']);self.assertFalse(d['applied']);self.assertEqual(len(self.f.calls),1)
                if mode in ['late-error','late-timeout']:self.assertTrue(d['observed'])
    def test_raced_hold_active_and_topology_changes(self):
        for mode in ['hold-race','active-after','topology-after']:
            self.f.reset();p=self.plan();self.f.mode=mode;d=self.apply(p,code=1);self.assertEqual(d['status'],'uncertain');self.assertEqual(len(self.f.calls),1)
    def test_all_64_locales_deterministic(self):
        locales=[p.stem for p in (ROOT/'i18n').glob('*.ts')];self.assertEqual(len(locales),64)
        a=self.run_core('provider-inventory');b=self.run_core('provider-inventory',text=True)
        for locale in locales:
            self.assertEqual(a,self.run_core('provider-inventory',locale=locale));self.assertEqual(b,self.run_core('provider-inventory',locale=locale,text=True))
    def test_cli_rejects_extra_arguments(self):
        for args in [['provider-inventory','--json'],['battery-plan','a'*64,'1'],['battery-plan','a'*64,'enable','--confirm','a'*64],['battery-apply','a'*64,'enable'],
                     ['battery-plan','a'*64,'enable','--channel-fd','3'],['battery-plan','a'*64,'enable','--cancel-fd','3'],['provider-inventory','--format','json','--format','text']]:
            env=dict(PATH='/usr/bin',SYNAPSE_SYSTEM_TEST_BUS='unix:path=/nonexistent')
            for key in ['LD_LIBRARY_PATH','ASAN_OPTIONS','UBSAN_OPTIONS','LSAN_OPTIONS']:
                if key in os.environ:env[key]=os.environ[key]
            r=subprocess.run([CORE]+(['system'] if PUBLIC else [])+['power',*args],env=env,capture_output=True,timeout=4)
            self.assertEqual(r.returncode,2);self.assertEqual(r.stdout,b'')
    def test_read_timeout_and_no_host_fallback(self):
        self.f.mode='get-timeout'
        self.assertEqual(self.run_core('provider-inventory',code=3)['reason'],'backend-error');self.assertEqual(self.f.calls,[])
        for address in [None,'']:
            env={'PATH':'/usr/bin'}
            for key in ['LD_LIBRARY_PATH','ASAN_OPTIONS','UBSAN_OPTIONS','LSAN_OPTIONS']:
                if key in os.environ:env[key]=os.environ[key]
            if address is not None:env['SYNAPSE_SYSTEM_TEST_BUS']=address
            r=subprocess.run([CORE]+(['system'] if PUBLIC else [])+['power','provider-inventory','--format','json'],env=env,capture_output=True,timeout=4)
            self.assertEqual(r.returncode,3);self.assertEqual(json.loads(r.stdout)['reason'],'provider-unavailable');self.assertEqual(r.stderr,b'')
    def test_z_owner_loss(self):
        p=self.plan();self.f.mode='owner-after';d=self.apply(p,code=1);self.assertEqual(d['status'],'uncertain')
        self.assertEqual(self.run_core('provider-inventory',code=3)['reason'],'provider-unavailable')
if __name__=='__main__':
    p=argparse.ArgumentParser();p.add_argument('--core',required=True);p.add_argument('--public',action='store_true');a=p.parse_args();CORE=str(Path(a.core).resolve());PUBLIC=a.public
    unittest.main(argv=['test-power'],verbosity=2)
