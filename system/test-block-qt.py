#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""QML/Qt -> fixed test wrapper -> public C CLI -> C helper -> synthetic BlueZ."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile

spec = importlib.util.spec_from_file_location('block_fixture', Path(__file__).with_name('test-block.py'))
block = importlib.util.module_from_spec(spec); spec.loader.exec_module(block)

def digest(path):
    assert path.stat().st_size < 32*1024*1024
    return hashlib.sha256(path.read_bytes()).hexdigest()

def main():
    parser = argparse.ArgumentParser()
    for key in ['core','gui','library-path','output-root']: parser.add_argument('--'+key,required=True,type=Path)
    args=parser.parse_args(); core=args.core.resolve(); gui=args.gui.resolve(); library=args.library_path.resolve()
    assert core.is_file() and gui.is_file() and library.is_dir()
    args.output_root.mkdir(parents=True,exist_ok=True)
    output=Path(tempfile.mkdtemp(prefix='run-',dir=args.output_root.resolve()))
    runtime=output/'runtime'; home=output/'home'; runtime.mkdir(mode=0o700); home.mkdir(mode=0o700)
    wrapper=gui.parent/'pairing-test-cli.py'; module=gui.parent/'pair-test-qml/Synapse/Settings/System/libsynapse_settings_system_qml.so'
    assert str(wrapper).encode('utf-16-le') in module.read_bytes() or str(wrapper).encode() in module.read_bytes()
    artifacts={str(p):digest(p) for p in [core,gui,wrapper,module]}
    fixture=block.BlockFixture(); scenarios=[]
    try:
        for locale in ['en_US','it_IT','ar']:
            for action,mode in [('block','apply'),('unblock','apply'),('block','connected'),('block','offline'),('unblock','offline'),
                                ('block','cancel'),('block','uncertain'),('unblock','uncertain'),('block','timeout'),('block','reappear')]:
                fixture.reset(); fixture.setup_block(action)
                fixture.connected=mode=='connected'
                if mode=='offline': fixture.powered=False; fixture.power_state='off-blocked'
                fixture.mode='mismatch' if mode=='uncertain' else mode if mode in ['timeout','reappear'] else 'delay'
                screenshot=str(output/(action+'-it_IT.png')) if locale=='it_IT' and mode=='apply' else ''
                config={'schema':'synapse.settings.bluetooth.private-fixture/v1','core':str(core),'libraryPath':str(library),
                        'bus':os.environ['DBUS_SESSION_BUS_ADDRESS'],'mode':mode,'controlAction':action,'screenshot':screenshot}
                path=gui.parent/'pairing-fixture.json'; path.write_text(json.dumps(config)); path.chmod(0o600)
                env={'PATH':'/usr/bin','LANG':locale+'.UTF-8','LC_ALL':locale+'.UTF-8',
                     'QT_QPA_PLATFORM':'offscreen','QT_QUICK_BACKEND':'software','QT_QUICK_CONTROLS_STYLE':'Basic',
                     'QT_IM_MODULE':'compose','QT_ACCESSIBILITY':'0','NO_AT_BRIDGE':'1',
                     'HOME':str(home),'XDG_RUNTIME_DIR':str(runtime),'XDG_CONFIG_HOME':str(home/'config'),'XDG_DATA_HOME':str(home/'data'),
                     'XDG_CACHE_HOME':str(home/'cache'),'XDG_STATE_HOME':str(home/'state'),
                     'DBUS_SESSION_BUS_ADDRESS':'unix:path=/nonexistent','DBUS_SYSTEM_BUS_ADDRESS':'unix:path=/nonexistent'}
                process=subprocess.run([str(gui)],env=env,capture_output=True,stdin=subprocess.DEVNULL,timeout=24)
                log=process.stdout+process.stderr; assert len(log)<=131072
                (output/(locale+'-'+action+'-'+mode+'.log')).write_bytes(log)
                assert process.returncode==0 and b'3 passed, 0 failed' in log, f'Qt failed: {output}, {locale}/{action}/{mode}'
                assert not any(x in log for x in [b'QWARN',b'QFATAL',b'FAIL!',b'Warning:'])
                assert fixture.calls==([] if mode=='cancel' else [['Blocked',action=='block']]), fixture.calls
                if mode=='offline': assert not fixture.powered and fixture.power_state=='off-blocked'
                scenarios.append({'locale':locale,'action':action,'mode':mode,'qtPassed':3,'calls':fixture.calls.copy()})
    finally: fixture.close()
    assert artifacts=={p:digest(Path(p)) for p in artifacts}
    receipt={'schema':'synapse.settings.bluetooth.block.native-fixture/v1','status':'passed','privateBus':True,
             'pipeline':['QML','typed-Qt','private-command-wrapper','public-C-dispatcher','C-helper','synthetic-BlueZ'],
             'installed':False,'activated':False,'liveMutation':False,'hardwareQualified':False,'nativePopupQualified':False,
             'targetIsaQualified':False,'realBluezQualified':False,'kernelEnforcementQualified':False,'artifacts':artifacts,'scenarios':scenarios}
    (output/'receipt.json').write_text(json.dumps(receipt,indent=2)+'\n')
    (output/'evidence.sha256').write_text(''.join(f'{digest(p)}  {p.name}\n' for p in sorted(output.iterdir()) if p.is_file()))
    print(f'BLOCK_NATIVE_PASS scenarios={len(scenarios)} evidence={output}')

if __name__=='__main__': main()
