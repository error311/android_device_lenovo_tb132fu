#!/usr/bin/env python3
"""Offline failure sequencing for the actual fixed fstab script.

Every provider is replaced before entry, with a private /dev and no network.
No real mount, device transport or kernel qualification is performed.
"""
import json
import os
from pathlib import Path
import subprocess
import shutil
import tempfile
import unittest

OLD = '9b841e46e3424b46d19126b3f31a269075f5f6a6fb8489b7cd025cb2aeeee0c8'
NEW = '8d145adeb87b823d261449921a7114f8017c0a23416d7f65cf5dbd8081df8194'
BWRAP = shutil.which('bwrap')
assert BWRAP, 'Bubblewrap is required before entering any script test'
PROVIDER = r'''#!/usr/bin/python3
import json,os,sys
from pathlib import Path
p=Path(os.environ['TB132FU_SCRIPT_TEST_STATE']);s=json.loads(p.read_text())
name=Path(sys.argv[0]).name;args=sys.argv[1:];s['calls'].append([name,args]);rc=0;out=''
if name=='id':out='u:r:tb132fu_bootstrap:s0'
elif name=='getprop':
    if args==['ro.boot.tb132fu_r']:out='v514'
    elif args==['sys.boot_completed']:out='1'
    elif args==['init.svc.camerahalserver']:
        out='running' if s.get('requested') and s['case']!='hal-never-running' else 'stopped'
    else:raise AssertionError('Unexpected property read')
elif name=='setprop':
    raise AssertionError('The camera worker must not queue a start property')
elif name=='tb132fu-startup':
    assert args==['--camera-offer']
    s['offered']=True
    if s['case']=='offer-failure':rc=98
elif name=='cat':
    if args==['/proc/tb132fu_camera_native_guard']:
        s['guard_reads']=s.get('guard_reads',0)+1
        out=('enabled=1 phase=1 ready=1 error=0 owner=0 generation=0 deadline_ns=0 cpu_ns=0 thermal_ns=0 max_mC=42000 snapshot_ret=0'
             if s['case']!='guard-failure' else 'enabled=1 phase=3 ready=0 error=-110 owner=0 generation=0 deadline_ns=0 cpu_ns=0 thermal_ns=0 max_mC=42000 snapshot_ret=0')
    else:
        assert args==['/proc/self/mountinfo']
        out='1 0 0:1 / /vendor ro - ext4 /dev/vendor ro\n2 0 0:2 / /system_ext ro - ext4 /dev/system_ext ro\n'
        if s['bound']:out+='3 2 0:2 /etc/tb132fu-startup/fstab.mt8797 /vendor/etc/fstab.mt8797 '+('ro' if s.get('ro') else 'rw')+' - ext4 /dev/system_ext ro\n'
elif name=='readlink':
    assert len(args)==2 and args[0]=='-f';out=args[1]
elif name=='stat':
    assert args[:2]==['-c','%d:%i'];out='100:200' if args[2].startswith('/system_ext/') or s['bound'] else '10:20'
elif name=='sleep':pass
elif name=='sha256sum':
    assert len(args)==1
    if args[0]=='/vendor/etc/fstab.mt8797':
        if s['bound'] and s['case']=='post-read-failure':rc=13
        else:
            value=s['new'] if s['bound'] or s['case']=='already-correct' else s['old']
            if s['case']=='unsupported-input' or (s['bound'] and s['case']=='post-mismatch'):value='f'*64
            out=value+'  '+args[0]
    elif args[0]=='/system_ext/etc/tb132fu-startup/fstab.mt8797':
        out=('f'*64 if s['case']=='bad-source' else s['new'])+'  '+args[0]
    else:raise AssertionError('Unexpected file read')
elif name=='mount':
    assert args[0]=='-o' and args[2:]==['/system_ext/etc/tb132fu-startup/fstab.mt8797','/vendor/etc/fstab.mt8797']
    if args[1]=='bind':
        if s['case']=='bind-failure':rc=31
        else:s['bound']=True
    else:
        assert args[1]=='remount,bind,ro'
        if s['case'] in ['remount-failure','inverse-failure']:rc=32
        else:s['ro']=True
elif name=='umount':
    assert args==['/vendor/etc/fstab.mt8797']
    if s['case']=='inverse-failure':rc=41
    else:s['bound']=False;s['ro']=False
elif name=='log':pass
else:raise AssertionError('Unexpected provider '+name)
p.write_text(json.dumps(s))
if 'mountinfo' in s:
    view='1 0 0:1 / /vendor ro - ext4 /dev/vendor ro\n2 0 0:2 / /system_ext ro - ext4 /dev/system_ext ro\n'
    if s['bound']:view+='3 2 0:2 /etc/tb132fu-startup/fstab.mt8797 /vendor/etc/fstab.mt8797 '+('ro' if s.get('ro') else 'rw')+' - ext4 /dev/system_ext ro\n'
    Path(s['mountinfo']).write_text(view)
if out:print(out)
sys.exit(rc)
'''


class FstabTransactionTests(unittest.TestCase):
    def run_case(self, case, expected, bound, repeat=False):
        with tempfile.TemporaryDirectory(prefix='tb132fu-startup-fs-') as directory:
            root = Path(directory)
            providers = root / 'providers'
            providers.mkdir()
            program = providers / 'provider'
            program.write_text(PROVIDER)
            program.chmod(0o755)
            for name in ['id', 'getprop', 'sha256sum', 'mount', 'umount', 'log', 'cat', 'stat', 'readlink']:
                (providers / name).symlink_to('provider')
            state = root / 'state.json'
            proc = root / 'proc'
            (proc / 'self').mkdir(parents=True)
            mountinfo = proc / 'self/mountinfo'
            mountinfo.write_text('1 0 0:1 / /vendor ro - ext4 /dev/vendor ro\n2 0 0:2 / /system_ext ro - ext4 /dev/system_ext ro\n')
            state.write_text(json.dumps({'case': case, 'bound': False, 'calls': [],
                                         'old': OLD, 'new': NEW, 'mountinfo': str(mountinfo)}))
            script = Path(__file__).with_name('scripts') / 'tb132fu_native_sd_fstab.sh'
            command = [BWRAP, '--unshare-all', '--die-with-parent', '--ro-bind', '/', '/',
                       '--dev', '/dev', '--bind', directory, directory, '--bind', str(proc), '/proc',
                       '/bin/bash', str(script)]
            result = subprocess.run(command, env={**os.environ, 'PATH': str(providers),
                                    'TB132FU_SCRIPT_TEST_STATE': str(state)}, capture_output=True)
            actual = json.loads(state.read_text())
            self.assertEqual(result.returncode, expected, result.stderr.decode())
            self.assertEqual(actual['bound'], bound)
            if repeat:
                prior_mounts = sum(name in ['mount', 'umount'] for name, _ in actual['calls'])
                result = subprocess.run(command, env={**os.environ, 'PATH': str(providers),
                                        'TB132FU_SCRIPT_TEST_STATE': str(state)}, capture_output=True)
                actual = json.loads(state.read_text())
                self.assertEqual(result.returncode, expected, result.stderr.decode())
                self.assertEqual(actual['bound'], bound)
                self.assertEqual(sum(name in ['mount', 'umount'] for name, _ in actual['calls']), prior_mounts)
            return actual['calls']

    def test_preflight_accepts_original_or_already_correct_without_mounts(self):
        for case in ('success', 'already-correct'):
            calls = self.run_case(case, 0, False, repeat=True)
            self.assertFalse(any(name in ('mount', 'umount') for name, _ in calls))

    def test_unaccepted_input_or_source_cannot_offer(self):
        for case, code in [('unsupported-input', 92), ('bad-source', 94)]:
            with self.subTest(case=case):
                calls = self.run_case(case, code, False)
                self.assertFalse(any(name in ('mount', 'umount') for name, _ in calls))


class CameraRetirementTests(unittest.TestCase):
    def run_camera(self, case, unlock_failure, expected, offered):
        with tempfile.TemporaryDirectory(prefix='tb132fu-camera-startup-') as directory:
            root = Path(directory)
            providers = root / 'providers'
            providers.mkdir()
            program = providers / 'provider'
            program.write_text(PROVIDER)
            program.chmod(0o755)
            for name in ['id', 'getprop', 'setprop', 'cat', 'sleep', 'log', 'tb132fu-startup']:
                (providers / name).symlink_to('provider')
            (providers / 'grep').symlink_to(shutil.which('grep'))
            power = root / 'power'
            power.mkdir()
            (power / 'wake_lock').touch()
            unlock = power / 'wake_unlock'
            if unlock_failure:
                unlock.mkdir()
            else:
                unlock.touch()
            state = root / 'state.json'
            state.write_text(json.dumps({'case': case, 'calls': [], 'bound': False}))
            script = Path(__file__).with_name('scripts') / 'tb132fu_camera_startup.sh'
            command = [BWRAP, '--unshare-all', '--die-with-parent', '--ro-bind', '/', '/',
                       '--dev', '/dev', '--bind', directory, directory,
                       '--bind', str(power), '/sys/power', '/bin/bash', str(script)]
            result = subprocess.run(command, env={**os.environ, 'PATH': str(providers),
                                    'TB132FU_SCRIPT_TEST_STATE': str(state)}, capture_output=True)
            actual = json.loads(state.read_text())
            self.assertEqual(result.returncode, expected, result.stderr.decode())
            self.assertEqual(actual['guard_reads'], 6 if offered else 300)
            hold = (power / 'wake_lock').read_text()
            self.assertRegex(hold, r'^tb132fu-camera-startup-[0-9]+ 90000000000\n$')
            self.assertEqual(bool(actual.get('offered')), offered)
            if not unlock_failure:
                # The PID1 reap callback owns both successful and failed offer
                # exits. Pre-offer failure still releases locally.
                self.assertEqual(unlock.read_text(), '' if offered else hold.split()[0] + '\n')

    def test_offer_transfers_hold_only_to_tracked_child_reaper(self):
        self.run_camera('camera-success', False, 0, True)
        self.run_camera('offer-failure', False, 98, True)
        self.run_camera('guard-failure', False, 96, False)

    def test_failed_release_preserves_first_failure(self):
        self.run_camera('guard-failure', True, 96, False)


if __name__ == '__main__':
    unittest.main()
