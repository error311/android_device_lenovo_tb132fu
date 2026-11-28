#!/usr/bin/env python3
"""Build the TB132FU speaker profile from the retained vendor configuration.

Patchers are Alex's Pure Pixel speaker-limit v3 / Dolby-DAP v6 workarounds.
This host-only producer verifies the complete resulting XML trees before use.
"""
import argparse
import copy
import hashlib
import json
from pathlib import Path
import subprocess
import xml.etree.ElementTree as ET


def canonical(element):
    return (element.tag, sorted(element.attrib.items()), (element.text or '').strip(),
            [canonical(child) for child in element])


def local(element):
    return element.tag.rsplit('}', 1)[-1]


def expected(name, original):
    root = copy.deepcopy(original)
    if name == 'audio_effects.xml':
        declarations = [e for e in root.iter() if local(e) == 'effect'
                        and e.get('name') == 'dap']
        assert len(declarations) == 1
        assert declarations[0].get('uuid').lower() == '9d4921da-8225-4f29-aefa-39537a04bcaa'
        music = root.findall('.//{*}postprocess/{*}stream[@type="music"]')
        assert len(music) == 1
        assert [e.get('effect') for e in music[0]] == ['dlb_music_listener']
        namespace = root.tag.rsplit('}', 1)[0] + '}'
        music[0].insert(0, ET.Element(namespace + 'apply', {'effect': 'dap'}))
    elif name == 'dax-default.xml':
        boost = bass = 0
        for element in root.iter():
            if local(element) == 'endpoint_type' and element.get('id') == 'speaker':
                for child in element.iter():
                    if local(child) == 'volmax-boost':
                        child.set('value', '0')
                        boost += 1
            if local(element) == 'tuning' and element.get('endpoint_type') == 'speaker':
                for child in element.iter():
                    if local(child) == 'virtual-bass-mode':
                        child.set('value', '0')
                        bass += 1
        assert boost >= 1 and bass == 2
    elif name == 'audio_device.xml':
        paths = [e for e in root.iter() if local(e) == 'path'
                 and e.get('name') == 'speaker_output_mode_music']
        assert len(paths) == 1
        controls = [e for e in paths[0].iter()
                    if e.get('name') in {f'SPK{i} Delta Select' for i in range(1, 5)}]
        assert len(controls) == 4 and all(e.get('value') == '1' for e in controls)
        for control in controls:
            control.set('value', '3')
    else:
        refs = [e for e in root.iter() if local(e) == 'reference'
                and e.get('name') == 'DEFAULT_DEVICE_CATEGORY_SPEAKER_VOLUME_CURVE']
        assert len(refs) == 1
        points = [e for e in refs[0] if (e.text or '').strip() == '100,0']
        assert len(points) == 1
        points[0].text = '100,-300'
    return root


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--vendor-etc', required=True, type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--receipt', required=True, type=Path)
    args = parser.parse_args()
    assert not args.out.exists() and not args.receipt.exists()
    patches = Path(__file__).resolve().parent.parent / 'audio/patches'
    jobs = [('audio_effects.xml', 'patch_effects.sh', []),
            ('dolby/dax-default.xml', 'patch_dax.sh', []),
            ('audio_device.xml', 'patch_device.sh', ['3']),
            ('default_volume_tables.xml', 'patch_curve.sh', ['-300'])]
    sha = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()
    originals = {name: ET.parse(args.vendor_etc / name).getroot() for name, _, _ in jobs}
    targets = {name: expected(Path(name).name, root) for name, root in originals.items()}
    policy = ET.parse(args.vendor_etc / 'audio_policy_volumes.xml').getroot()
    users = [e for e in policy.iter()
             if e.get('ref') == 'DEFAULT_DEVICE_CATEGORY_SPEAKER_VOLUME_CURVE']
    assert len(users) == 1 and users[0].get('stream') == 'AUDIO_STREAM_MUSIC'
    assert users[0].get('deviceCategory') == 'DEVICE_CATEGORY_SPEAKER'
    args.out.mkdir(parents=True, exist_ok=False)
    payloads = {}
    for name, patch, extra in jobs:
        source, destination = args.vendor_etc / name, args.out / Path(name).name
        subprocess.run(['/bin/sh', str(patches / patch), str(source),
                        str(destination), *extra], check=True)
        assert canonical(ET.parse(destination).getroot()) == canonical(targets[name]), name
        payloads[destination.name] = {'input_sha256': sha(source),
                                      'output_sha256': sha(destination),
                                      'patcher_sha256': sha(patches / patch)}
    with args.receipt.open('x') as stream:
        json.dump({'status': 'ALL_FOUR_AUDIO_XML_PAYLOADS_EXACT_SCOPE_PASS',
                   'payloads': payloads, 'generator_sha256': sha(Path(__file__).resolve()),
                   'speaker_only_volume_top_mB': -300, 'music_delta': 3,
                   'speaker_regulator_and_factory_calibration_unchanged': True}, stream, indent=2)
        stream.write('\n')
    print('PASS: DAP attachment, speaker tuning, four amp deltas and speaker-only volume headroom')


if __name__ == '__main__':
    main()
