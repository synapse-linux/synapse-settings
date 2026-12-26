#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""Rendered GUI -> typed Qt -> public CLI -> C -> isolated rfkill ABI fixture."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile

spec=importlib.util.spec_from_file_location('rfkill_fixture',Path(__file__).with_name('test-rfkill.py'))
rfkill=importlib.util.module_from_spec(spec); spec.loader.exec_module(rfkill)
def digest(path):
    assert path.stat().st_size < 32*1024*1024
    return hashlib.sha256(path.read_bytes()).hexdigest()
def main():
    parser=argparse.ArgumentParser()
    for key in ['core','gui','library-path','output-root']: parser.add_argument('--'+key,required=True,type=Path)
    args=parser.parse_args(); core=args.core.resolve(); gui=args.gui.resolve(); library=args.library_path.resolve()
    assert core.is_file() and gui.is_file() and library.is_dir()
    args.output_root.mkdir(parents=True,exist_ok=True); output=Path(tempfile.mkdtemp(prefix='run-',dir=args.output_root.resolve()))
    runtime=output/'runtime'; home=output/'home'; runtime.mkdir(mode=0o700); home.mkdir(mode=0o700)
    wrapper=gui.parent/'pairing-test-cli.py'; module=gui.parent/'pair-test-qml/Synapse/Settings/System/libsynapse_settings_system_qml.so'
    artifacts={str(p):digest(p) for p in [core,gui,wrapper,module]}; scenarios=[]
    for locale in ['en_US','it_IT','ar']:
        for mode in ['apply','cancel-plan','hard','hard-owner','v1','permission','denied','late-error','timeout','reappear']:
            with rfkill.Fixture(mode) as fixture:
                if mode in ['hard','hard-owner','v1']: fixture.nodes[3]=[2,1,1,2 if mode=='hard-owner' else 1]
                if mode=='permission': (fixture.root/'device').chmod(0o400)
                config={'schema':'synapse.settings.bluetooth.private-fixture/v1','core':str(core),'libraryPath':str(library),
                        'bus':'unix:path=/nonexistent','mode':mode,'rfkillRoot':str(fixture.root),
                        'screenshot':str(output/('rfkill-'+mode+'-it_IT.png')) if locale=='it_IT' and mode in ['apply','hard'] else ''}
                path=gui.parent/'pairing-fixture.json'; path.write_text(json.dumps(config)); path.chmod(0o600)
                env={'PATH':'/usr/bin','LANG':locale+'.UTF-8','LC_ALL':locale+'.UTF-8','QT_QPA_PLATFORM':'offscreen',
                     'QT_QUICK_BACKEND':'software','QT_QUICK_CONTROLS_STYLE':'Basic','QT_IM_MODULE':'compose','QT_ACCESSIBILITY':'0','NO_AT_BRIDGE':'1',
                     'HOME':str(home),'XDG_RUNTIME_DIR':str(runtime),'XDG_CONFIG_HOME':str(home/'config'),'XDG_DATA_HOME':str(home/'data'),
                     'XDG_CACHE_HOME':str(home/'cache'),'XDG_STATE_HOME':str(home/'state'),
                     'DBUS_SESSION_BUS_ADDRESS':'unix:path=/nonexistent','DBUS_SYSTEM_BUS_ADDRESS':'unix:path=/nonexistent'}
                p=subprocess.run([str(gui)],env=env,capture_output=True,stdin=subprocess.DEVNULL,timeout=18)
                log=p.stdout+p.stderr; assert len(log)<=131072; (output/(locale+'-'+mode+'.log')).write_bytes(log)
                assert p.returncode==0 and b'3 passed, 0 failed' in log, f'{output}: {locale}/{mode}'
                assert not any(x in log for x in [b'QWARN',b'QFATAL',b'FAIL!',b'Warning:'])
                expected=[[3,2,2,0,0]] if mode in ['apply','late-error','timeout','reappear'] else []
                assert fixture.writes==expected,fixture.writes
                assert fixture.nodes[7]==[1,1,0,0] and fixture.nodes[9]==[2,0,0,0]
                if not expected: assert not any(fixture.opens)
                scenarios.append({'locale':locale,'mode':mode,'qtPassed':3,'writes':fixture.writes.copy(),'bluezAbsent':True,'otherSyntheticRadiosUnchanged':True})
    assert artifacts=={p:digest(Path(p)) for p in artifacts}
    receipt={'schema':'synapse.settings.bluetooth.rfkill.native-fixture/v1','status':'passed',
             'pipeline':['QML','typed-Qt','private-command-wrapper','public-C-dispatcher','C-helper','synthetic-rfkill'],
             'installed':False,'activated':False,'liveMutation':False,'hostRfkillProbed':False,'hardwareQualified':False,'nativePopupQualified':False,
             'targetIsaQualified':False,'realKernelQualified':False,'artifacts':artifacts,'scenarios':scenarios}
    (output/'receipt.json').write_text(json.dumps(receipt,indent=2)+'\n')
    (output/'evidence.sha256').write_text(''.join(f'{digest(p)}  {p.name}\n' for p in sorted(output.iterdir()) if p.is_file()))
    print(f'RFKILL_NATIVE_PASS scenarios={len(scenarios)} evidence={output}')
if __name__=='__main__': main()
