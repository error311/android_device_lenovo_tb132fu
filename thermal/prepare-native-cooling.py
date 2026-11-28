#!/usr/bin/env python3
"""Adapt Lenovo's HIDL cooling map and refresh real states for fitted Linux 6.12.

The caller supplies its licensed vendor implementation. No proprietary payload
is embedded here. Temperature sensing, thresholds, watcher callbacks, file I/O,
and kernel cooling policy retain their original implementation. Each cooling
query uses the original enumerator to read actual current kernel states.
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct

ORIGINAL_SHA256 = '2621aa0f464f33176fdc158dcbb4195c021fca29e6ada3a5e478ac6cdad55b30'
NAMES = (
    (136, 0x7b64, 'thermal-devfreq-0', 'cpufreq-cpu0'),
    (137, 0x7be6, 'thermal-devfreq-1', 'cpufreq-cpu4'),
    (138, 0x8828, 'thermal-devfreq-2', 'cpufreq-cpu7'),
    # init_cl_path intentionally compares prefixes. Include the fitted GPU's
    # entire controller address, rather than claiming every devfreq device.
    (139, 0x7d21, 'thermal-devfreq-3', 'devfreq-13000000'),
)


def adapt(original):
    if hashlib.sha256(original).hexdigest() != ORIGINAL_SHA256:
        raise ValueError('unsupported vendor thermal implementation')
    if original[:6] != b'\x7fELF\x02\x01' or struct.unpack_from('<H', original, 18)[0] != 183:
        raise ValueError('expected little-endian ELF64 AArch64')
    phoff = struct.unpack_from('<Q', original, 32)[0]
    phsize, phnum = struct.unpack_from('<HH', original, 54)
    segments = [struct.unpack_from('<IIQQQQQQ', original, phoff+i*phsize)
                for i in range(phnum)]

    def offset(va, length):
        found = [p[2]+va-p[3] for p in segments
                 if p[0] == 1 and p[3] <= va and va+length <= p[3]+p[5]]
        if len(found) != 1:
            raise ValueError('ambiguous/non-file-backed address')
        return found[0]

    patched = bytearray(original)
    edits = []

    def edit(va, old, new, purpose):
        if len(old) != len(new):
            raise ValueError('layout-changing edit')
        at = offset(va, len(old))
        if bytes(patched[at:at+len(old)]) != old:
            raise ValueError('unexpected bytes at '+hex(va))
        patched[at:at+len(old)] = new
        edits.append({'va': hex(va), 'file_offset': at, 'old': old.hex(),
                      'new': new.hex(), 'purpose': purpose})

    for index, va, old_name, new_name in NAMES:
        old = old_name.encode()+b'\0'
        new = new_name.encode()+b'\0'
        if len(new) > len(old):
            raise ValueError('cooler name exceeds original storage')
        edit(va, old, new.ljust(len(old), b'\0'), 'cooling table row '+str(index))

    # Original row139: STR W23,[X24,#0x15b8]; ADRP X1,0x7000;
    # ADD X1,X1,#0xd21. W23=CPU(2), also used later for temperature metadata.
    # Materialize the SAME name with ADR, use caller-scratch W8 for GPU(3),
    # and store that one type. Keep X0, W23, all other rows, and BL unchanged.
    pc, target = 0x10f68, 0x7d21
    immediate = (target-pc) & ((1 << 21)-1)
    adr_x1 = 0x10000001 | ((immediate & 3) << 29) | ((immediate >> 2) << 5)
    old_store = 0xb9000000 | ((0x15b8 // 4) << 10) | (24 << 5) | 23
    new_store = (old_store & ~31) | 8
    at = offset(pc, 12)
    old = original[at:at+12]
    if struct.unpack_from('<I', old)[0] != old_store:
        raise ValueError('row139 type store changed')
    edit(pc, old, struct.pack('<III', adr_x1, 0x52800068, new_store),
         'row139 GPU type3; original string address and all other live registers retained')
    # A valid cached pathname says nothing about its current cooling state.
    # Original fill_cooling_devices skips init_cl_path when only path/type
    # validation succeeds, retaining boot-time values indefinitely. Invoke
    # that same path/type/value reader once on every query, then enter the
    # unchanged vector construction. X0 is still the original helper here.
    # No extra timer, thermal policy, setter or hardware read is introduced.
    pc, old_target, fresh_target = 0x132d8, 0x15eb0, 0x15ec0
    branch_link = lambda target: 0x94000000 | (((target-pc)//4) & 0x03ffffff)
    edit(pc, struct.pack('<I', branch_link(old_target)),
         struct.pack('<I', branch_link(fresh_target)),
         'read fresh native type/index/cur_state instead of validating a stale cache')
    edit(0x132dc, struct.pack('<I', 0x37000060), struct.pack('<I', 0x14000003),
         'continue after the single refresh; no second conditional refresh')
    result = bytes(patched)
    allowed = {i for e in edits for i in range(e['file_offset'], e['file_offset']+len(bytes.fromhex(e['old'])))}
    if len(result) != len(original) or any(a != b and i not in allowed
                                           for i, (a, b) in enumerate(zip(original, result))):
        raise ValueError('unexpected payload change')
    return result, {'original_sha256': ORIGINAL_SHA256,
                    'result_sha256': hashlib.sha256(result).hexdigest(),
                    'bytes': len(result), 'edits': edits,
                    'changed_bytes': sum(a != b for a, b in zip(original, result)),
                    'temperature_and_policy_logic_unchanged': True}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--input', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--receipt', type=Path, required=True)
    args = parser.parse_args()
    result, receipt = adapt(args.input.read_bytes())
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(result)
    args.receipt.write_text(json.dumps(receipt, indent=2)+'\n')
    print(receipt['result_sha256'])


if __name__ == '__main__':
    main()
