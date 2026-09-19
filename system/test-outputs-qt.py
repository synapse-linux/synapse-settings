#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""Rendered Settings -> typed Qt -> public C -> private Wayland wire fixture only."""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import subprocess
import tempfile

spec=importlib.util.spec_from_file_location('outputs_fixture',Path(__file__).with_name('test-outputs.py'))
outputs=importlib.util.module_from_spec(spec);spec.loader.exec_module(outputs)
def digest(path):
    assert path.stat().st_size < 32*1024*1024
    return hashlib.sha256(path.read_bytes()).hexdigest()
def main():
    p=argparse.ArgumentParser()
    for key in ['core','gui','library-path','output-root']: p.add_argument('--'+key,required=True,type=Path)
    args=p.parse_args();core=args.core.resolve();gui=args.gui.resolve();library=args.library_path.resolve()
    args.output_root.mkdir(parents=True,exist_ok=True);out=Path(tempfile.mkdtemp(prefix='run-',dir=args.output_root.resolve()))
    runtime=out/'runtime';runtime.mkdir(mode=0o700);home=out/'home';home.mkdir(mode=0o700)
    wrapper=gui.parent/'pairing-test-cli.py';module=gui.parent/'pair-test-qml/Synapse/Settings/System/libsynapse_settings_system_qml.so'
    artifacts={str(path):digest(path) for path in [core,gui,wrapper,module]};scenarios=[]
    for locale in ['en_US','it_IT','ar']:
        for mode in ['normal','v1','disabled','unknown','absent','timeout','dirty','scale']:
            with outputs.Fixture(mode) as f:
                config={'schema':'synapse.settings.bluetooth.private-fixture/v1','core':str(core),'libraryPath':str(library),
                        'bus':'unix:path=/nonexistent','mode':mode,'outputsRoot':str(f.root),
                        'screenshot':str(out/('outputs-'+mode+'-it_IT.png')) if locale=='it_IT' and mode=='normal' else ''}
                path=gui.parent/'pairing-fixture.json';path.write_text(json.dumps(config));path.chmod(0o600)
                env={'PATH':'/usr/bin','LANG':locale+'.UTF-8','LC_ALL':locale+'.UTF-8','QT_QPA_PLATFORM':'offscreen','QT_QUICK_BACKEND':'software',
                     'QT_QUICK_CONTROLS_STYLE':'Basic','QT_IM_MODULE':'compose','QT_ACCESSIBILITY':'0','NO_AT_BRIDGE':'1',
                     'HOME':str(home),'XDG_RUNTIME_DIR':str(runtime),'XDG_CONFIG_HOME':str(home/'config'),'XDG_CACHE_HOME':str(home/'cache'),
                     'DBUS_SESSION_BUS_ADDRESS':'unix:path=/nonexistent','DBUS_SYSTEM_BUS_ADDRESS':'unix:path=/nonexistent'}
                r=subprocess.run([str(gui)],env=env,capture_output=True,stdin=subprocess.DEVNULL,timeout=18)
                log=r.stdout+r.stderr;assert len(log)<=131072;(out/(locale+'-'+mode+'.log')).write_bytes(log)
                assert r.returncode==0 and b'3 passed, 0 failed' in log, f'{out}: {locale}/{mode}'
                assert not any(s in log for s in [b'QWARN',b'QFATAL',b'FAIL!',b'Warning:',b'PRIVATE-SERIAL'])
                expected=['get_registry','sync'] + ([] if mode=='absent' else ['bind-output-manager','sync'])
                assert f.requests==expected*2,(mode,f.requests)
                assert not f.errors,f.errors
                calls=json.loads(path.read_text())['calls']
                assert calls==[['system','display',action,'--format','json'] for action in ['inventory','outputs-inventory','inventory','outputs-inventory']]
                scenarios.append({'locale':locale,'mode':mode,'qtPassed':3,'requests':f.requests.copy(),'calls':calls,'configurationRequests':0,
                                  'backlightAndBusAbsent':True,'hostCompositorContacted':False})
    assert artifacts=={path:digest(Path(path)) for path in artifacts}
    receipt={'schema':'synapse.settings.display.outputs.native-fixture/v1','status':'passed',
             'pipeline':['QML','typed-Qt','private-command-wrapper','public-C-dispatcher','C-helper','synthetic-Wayland'],
             'installed':False,'activated':False,'liveMutation':False,'hostCompositorContacted':False,'hardwareQualified':False,
             'nativePopupQualified':False,'targetIsaQualified':False,'realCompositorQualified':False,'artifacts':artifacts,'scenarios':scenarios}
    (out/'receipt.json').write_text(json.dumps(receipt,indent=2)+'\n')
    (out/'evidence.sha256').write_text(''.join(f'{digest(path)}  {path.name}\n' for path in sorted(out.iterdir()) if path.is_file()))
    print(f'OUTPUTS_NATIVE_PASS scenarios={len(scenarios)} evidence={out}')
if __name__=='__main__':main()
