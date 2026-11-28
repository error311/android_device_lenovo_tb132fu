#!/usr/bin/env python3
"""Bind the fixed production loader to the selected seven Android modules.

Default is a read-only check. --write stages only the two reviewed headers,
before the device-source commit/build. No compilation or transport occurs.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
ORDER = ['conninfra.ko', 'connfem.ko', 'bluetooth.ko', 'btif_drv.ko',
         'bt_drv_6893.ko', 'wmt_chrdev_wifi.ko', 'wlan_drv_gen4m.ko']


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--cohort', type=Path, required=True)
    p.add_argument('--module-dir', type=Path, required=True)
    p.add_argument('--alias', required=True)
    p.add_argument('--write', action='store_true')
    args = p.parse_args()
    assert re.fullmatch(r'v[1-9][0-9]*', args.alias)
    cohort = json.loads(args.cohort.read_text())
    assert set(cohort['modules_sha256']) == set(ORDER)
    directory = cohort['module_directory']
    assert re.fullmatch(r'/system_ext/lib/modules/[A-Za-z0-9_.-]+', directory)
    rows = []
    for name in ORDER:
        source = args.module_dir / name
        assert source.is_file() and not source.is_symlink()
        with source.open('rb') as stream:
            digest = hashlib.file_digest(stream, 'sha256').hexdigest()
        assert digest == cohort['modules_sha256'][name], name
        rows.append('    {"' + directory + '/' + name + '", "' + digest + '", ' +
                    str(source.stat().st_size) + 'ULL},')
    contents = {
        'startup_contract.h': ('/* SPDX-License-Identifier: Apache-2.0 */\n'
            '#ifndef TB132FU_STARTUP_CONTRACT_H\n#define TB132FU_STARTUP_CONTRACT_H\n'
            '#define TB132FU_STARTUP_ALIAS "' + args.alias + '"\n#endif\n'),
        'radio_cohort.h': ('/* SPDX-License-Identifier: Apache-2.0 */\n'
            '/* Generated from the selected, source-locked Android seven-module cohort. */\n'
            '#ifndef TB132FU_RADIO_COHORT_H\n#define TB132FU_RADIO_COHORT_H\n'
            '#include "radio_loader.h"\n#include "startup_contract.h"\n'
            'static const struct tb132fu_radio_module tb132fu_radio_modules[] = {\n' +
            '\n'.join(rows) + '\n};\n#endif\n')}
    # Do not silently update a different startup protocol or signed RC/script.
    rc = (ROOT / 'init.tb132fu-612-radio.rc').read_text()
    assert set(re.findall(r'ro\.boot\.tb132fu_r=(v[0-9]+)', rc)) == {args.alias}
    for script in (ROOT / 'platform-init/scripts').glob('*.sh'):
        aliases = set(re.findall(r'getprop ro\.boot\.tb132fu_r\)" = (v[0-9]+)', script.read_text()))
        assert aliases <= {args.alias}, script.name
    for name, content in contents.items():
        target = ROOT / 'platform-init' / name
        if args.write:
            temporary = target.with_name(target.name + '.new')
            assert not temporary.exists()
            temporary.write_text(content)
            os.replace(temporary, target)
        else:
            assert target.read_text() == content, 'Stale production loader header: ' + name
    print(json.dumps({'status': 'EXACT_ANDROID_STARTUP_COHORT_HEADERS_PASS',
                      'modules': len(ORDER), 'alias': args.alias,
                      'source_staged': args.write, 'no_device_access': True}))


if __name__ == '__main__':
    main()
