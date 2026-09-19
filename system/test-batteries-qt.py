#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""QML -> typed Qt -> public C -> synthetic UPower, without real hardware."""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import subprocess
import tempfile
spec=importlib.util.spec_from_file_location('battery_fixture',Path(__file__).with_name('test-batteries.py'))
battery=importlib.util.module_from_spec(spec);spec.loader.exec_module(battery)
def digest(path):
    assert path.stat().st_size<32*1024*1024
    return hashlib.sha256(path.read_bytes()).hexdigest()
def main():
    parser=argparse.ArgumentParser()
    for key in ['core','gui','library-path','output-root']:parser.add_argument('--'+key,required=True,type=Path)
    a=parser.parse_args();core=a.core.resolve();gui=a.gui.resolve();library=a.library_path.resolve()
    a.output_root.mkdir(parents=True,exist_ok=True);out=Path(tempfile.mkdtemp(prefix='run-',dir=a.output_root.resolve()))
    runtime=out/'runtime';runtime.mkdir(mode=0o700);home=out/'home';home.mkdir(mode=0o700)
    artifacts={str(p):digest(p) for p in [core,gui,gui.parent/'pairing-test-cli.py',gui.parent/'pair-test-qml/Synapse/Settings/System/libsynapse_settings_system_qml.so']}
    scenarios=[];f=battery.Fixture()
    try:
        for locale in ['en_US','it_IT','ar']:
            for mode in ['unsupported','unsupported-retained','support-unknown-limits','supported-zero','firmware','normal','one','empty','absent','unknown','legacy','ac','changed','timeout','no-provider']:
                f.reset();f.mode=mode;f.name(mode!='no-provider')
                config={'schema':'synapse.settings.bluetooth.private-fixture/v1','core':str(core),'libraryPath':str(library),'bus':f.address,'mode':mode,'batteriesFixture':True}
                path=gui.parent/'pairing-fixture.json';path.write_text(json.dumps(config));path.chmod(0o600)
                env={'PATH':'/usr/bin','LANG':locale+'.UTF-8','LC_ALL':locale+'.UTF-8','QT_QPA_PLATFORM':'offscreen','QT_QUICK_BACKEND':'software',
                     'QT_QUICK_CONTROLS_STYLE':'Basic','QT_IM_MODULE':'compose','QT_ACCESSIBILITY':'0','NO_AT_BRIDGE':'1',
                     'HOME':str(home),'XDG_RUNTIME_DIR':str(runtime),'XDG_CONFIG_HOME':str(home/'config'),'XDG_CACHE_HOME':str(home/'cache'),
                     'DBUS_SESSION_BUS_ADDRESS':'unix:path=/nonexistent','DBUS_SYSTEM_BUS_ADDRESS':'unix:path=/nonexistent'}
                if locale=='it_IT' and mode in ['normal','unsupported','support-unknown-limits','supported-zero','firmware']:
                    env['SYSTEM_SCREENSHOT']=str(out/('batteries-'+mode+'-it_IT.png'))
                r=subprocess.run([str(gui)],env=env,capture_output=True,stdin=subprocess.DEVNULL,timeout=16)
                log=r.stdout+r.stderr;(out/(locale+'-'+mode+'.log')).write_bytes(log)
                assert len(log)<=131072 and r.returncode==0 and b'3 passed, 0 failed' in log,(out,locale,mode)
                assert not any(x in log for x in [b'QWARN',b'QFATAL',b'FAIL!',b'Warning:',b'PRIVATE-'])
                calls=json.loads(path.read_text())['calls'];assert [row[2] for row in calls]==['inventory','batteries-inventory','inventory'],calls
                assert all(row[:2]==['system','power'] and row[-2:]==['--format','json'] and len(row)==5 for row in calls)
                assert not f.errors and set(row[0] for row in f.calls)<={'GetAll','EnumerateDevices','GetDisplayDevice'}
                if mode=='no-provider':assert not f.calls
                scenarios.append({'locale':locale,'mode':mode,'qtPassed':3,'calls':calls,'providerCalls':f.calls.copy(),'ppdPresent':False,'mutations':0,'chargePresentationChecked':mode not in ['absent','empty','changed','timeout','no-provider']})
    finally:f.close()
    assert artifacts=={p:digest(Path(p)) for p in artifacts}
    receipt={'schema':'synapse.settings.power.batteries.native-fixture/v1','status':'passed',
        'pipeline':['QML','typed-Qt','private-command-wrapper','public-C-dispatcher','C-helper','synthetic-UPower'],
        'installed':False,'activated':False,'liveMutation':False,'hostProviderContacted':False,'hardwareQualified':False,
        'nativePopupQualified':False,'targetIsaQualified':False,'artifacts':artifacts,'scenarios':scenarios}
    (out/'receipt.json').write_text(json.dumps(receipt,indent=2)+'\n')
    (out/'evidence.sha256').write_text(''.join(f'{digest(p)}  {p.name}\n' for p in sorted(out.iterdir()) if p.is_file()))
    print(f'BATTERIES_NATIVE_PASS scenarios={len(scenarios)} evidence={out}')
if __name__=='__main__':main()
