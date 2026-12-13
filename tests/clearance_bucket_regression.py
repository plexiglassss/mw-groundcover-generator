"""Compare complete 0.6.15/candidate ESPs at the new 512-unit clearance buckets.

Usage: python clearance_bucket_regression.py BASELINE_SMOKE CANDIDATE_SMOKE [--report OUTPUT.json]
The two executables must use the same compiler/platform for byte comparisons.
"""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import tempfile


def pack(fmt, *values):
    return struct.pack('<' + fmt, *values)


def sub(tag, data):
    return tag.encode('ascii') + pack('I', len(data)) + data


def rec(tag, data):
    return tag.encode('ascii') + pack('III', len(data), 0, 0) + data


def text(value):
    return value.encode('ascii') + b'\0'


def nif_string(value):
    value = value.encode('ascii')
    return pack('I', len(value)) + value


def quad_nif(vertices, explicit=False):
    av = nif_string('') + pack('IIH', 0xffffffff, 0xffffffff, 0)
    av += pack('3f9ff3fII', 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0)
    data = pack('HI', 4, 1) + b''.join(pack('3f', *v) for v in vertices)
    data += pack('I4fIHIHI', 0, 0, 0, 0, 1000, 0, 0, 0, 2, 6) + pack('6HH', 0, 1, 2, 0, 2, 3, 0)
    return (b'NetImmerse File Format, Version 4.0.0.2\n' + pack('II', 0x04000002, 3)
            + nif_string('RootCollisionNode' if explicit else 'NiNode') + av + pack('III', 1, 1, 0)
            + nif_string('NiTriShape') + av + pack('II', 2, 0xffffffff)
            + nif_string('NiTriShapeData') + data + pack('II', 1, 0))


def reference(identity, x, y, scale=1):
    return (sub('FRMR', pack('I', 1)) + sub('NAME', text(identity)) + sub('XSCL', pack('f', scale))
            + sub('DATA', pack('6f', x, y, 0, 0, 0, 0)))


def fixture(identity, model, x, y, scale=1):
    result = rec('TES3', sub('HEDR', pack('fI', 1.3, 0) + bytes(288) + pack('I', 7)))
    result += rec('LTEX', sub('NAME', text('grass_tex')) + sub('INTV', pack('I', 0)) + sub('DATA', text('grass.dds')))
    result += rec('STAT', sub('NAME', text(identity)) + sub('MODL', text(model)))
    source_x = math.floor(x / 8192)
    for cell_x in (-1, 0):
        refs = reference(identity, x, y, scale) if cell_x == source_x else b''
        result += rec('CELL', sub('NAME', text('')) + sub('DATA', pack('iii', 0, cell_x, 0)) + refs)
        result += rec('LAND', sub('INTV', pack('ii', cell_x, 0))
                      + sub('VHGT', pack('f', 0) + bytes(65 * 65))
                      + sub('VTEX', pack('256H', *([1] * 256))))
    return result


def f32(value):
    return struct.unpack('<f', pack('f', value))[0]


def adjacent_f32(value, direction):
    bits = struct.unpack('<I', pack('f', value))[0]
    bits += 1 if ((direction > 0) == (value > 0)) else -1
    return struct.unpack('<f', pack('I', bits))[0]


def positions(data):
    result = set()
    offset = 0
    while offset < len(data):
        tag, length = data[offset:offset + 4], struct.unpack_from('<I', data, offset + 4)[0]
        body = data[offset + 16:offset + 16 + length]
        offset += 16 + length
        if tag != b'CELL':
            continue
        at = 0
        while at < len(body):
            subtag, size = body[at:at + 4], struct.unpack_from('<I', body, at + 4)[0]
            payload = body[at + 8:at + 8 + size]
            at += 8 + size
            if subtag == b'DATA' and size == 24:
                result.add(struct.unpack('<6f', payload)[:2])
    return result


CONFIG = '''[global]
bLawnmower=1
bLawnmowerMeshClearance={mesh}
bLawnmowerDeepClean=0
bLawnmowerArchitectureClearance=0
bLawnmowerStaticFootprint=0
bLawnmowerPatches=0
bLawnmowerScaleDownVegetation={scale_vegetation}
fLawnmowerPatchPadding=0
fLawnmowerGeneratedFootprint=10
fLawnmowerPatchFootprint=14
iZPositionModifier=0
[grass_tex]
bPlaceGrass=1
iGap=512
sChance0=100
sMesh0=x/{grass}.nif
fMinHeight=-100
fMaxHeight=1000
fMaximumAngle=180
fPosMin={jitter_min}
fPosMax={jitter_max}
fSclMin=1
fSclMax=1
'''


def run(executable, ini, world, output, openmw, workers):
    env = dict(os.environ)
    for variable in ('MWGC_TEST_WRITE_CONTROL', 'MWGC_TEST_SEED', 'MWGC_TEST_REGENERATE', 'MWGC_TEST_LOG'):
        env.pop(variable, None)
    env.update(MWGC_WORKERS=str(workers), MWGC_DISABLE_MODEL_CACHE='1', MWGC_DISABLE_CELL_CACHE='1')
    completed = subprocess.run([str(executable), str(ini), str(world), str(output), str(openmw)],
                               env=env, capture_output=True, text=True, timeout=60)
    assert completed.returncode == 0, f'{executable.name}: {completed.stdout}\n{completed.stderr}'
    return output.read_bytes()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('baseline', type=Path)
    parser.add_argument('candidate', type=Path)
    parser.add_argument('--report', type=Path)
    args = parser.parse_args()
    baseline, candidate = args.baseline.resolve(), args.candidate.resolve()
    executable_hashes = {str(executable): hashlib.sha256(executable.read_bytes()).hexdigest()
                         for executable in (baseline, candidate)}
    results = []
    fixed_results = []
    with tempfile.TemporaryDirectory(prefix='clearance_bucket_regression_') as temporary:
        root = Path(temporary)
        meshes = root / 'data/meshes/x'
        meshes.mkdir(parents=True)
        # The mini grass mesh has a rotated visual reach below the 10-unit root
        # footprint. Missing grass has zero resolved reach. Both must still cut.
        (meshes / 'mini.nif').write_bytes(quad_nif([(-.1, 0, 0), (.1, 0, 0), (.1, 0, .5), (-.1, 0, .5)]))
        (meshes / 'rock.nif').write_bytes(quad_nif([(0, -64, -32), (0, 64, -32), (0, 64, 128), (0, -64, 128)], explicit=True))
        openmw = root / 'openmw.cfg'
        openmw.write_text(f'data="{root / "data"}"\n', encoding='utf-8')
        for boundary in (-512.0, 512.0):
            for direction in (-1, 0, 1):
                target_x = boundary if not direction else adjacent_f32(boundary, direction)
                delta = target_x - boundary
                # The legacy uniform_real implementation does not support a
                # nonzero zero-width range. Use a narrow genuine interval that
                # still rounds to the target representable X at this boundary.
                jitter_min = delta - 1e-9 if direction else 0
                jitter_max = delta + 1e-9 if direction else 0
                for kind in ('missing', 'mini', 'negative_legacy_tree'):
                    name = f'{kind}_{int(boundary)}_{direction:+d}'
                    if kind == 'negative_legacy_tree':
                        world_bytes = fixture('flora_tree_test', 'x/missing.nif', boundary - 12, 1024, -1)
                        config = CONFIG.format(mesh=0, scale_vegetation=1, grass='mini', jitter_min=repr(jitter_min), jitter_max=repr(jitter_max))
                    else:
                        # Geometry ends two units before the bucket boundary;
                        # only the grass root envelope reaches across to it.
                        world_bytes = fixture('ex_rock_test', 'x/rock.nif', boundary - 2, 1024)
                        config = CONFIG.format(mesh=1, scale_vegetation=0, grass=kind, jitter_min=repr(jitter_min), jitter_max=repr(jitter_max))
                    ini, world = root / (name + '.ini'), root / (name + '.esm')
                    ini.write_text(config, encoding='utf-8')
                    world.write_bytes(world_bytes)
                    original = run(baseline, ini, world, root / (name + '_baseline.esp'), openmw, 1)
                    original_positions = positions(original)
                    def under_probe(values):
                        return any(x == target_x and abs(y - 1024) < .001 for x, y in values)
                    assert not under_probe(original_positions), f'{name}: probe was not blocked in baseline'
                    assert any(abs(x - (boundary + 512 + delta)) < .001 and abs(y - 1024) < .001
                               for x, y in original_positions), f'{name}: clear comparison probe missing'
                    for workers in (1, 8):
                        revised = run(candidate, ini, world, root / (name + f'_w{workers}.esp'), openmw, workers)
                        assert revised == original, f'{name}, {workers} workers: complete ESP differs from baseline'
                        assert not under_probe(positions(revised)), f'{name}: root protection lost'
                    results.append({'case': name, 'root_probe_x': target_x, 'root_probe_y_range': [1023.999, 1024.001],
                                    'references': len(original_positions), 'bytes': len(original),
                                    'sha256': hashlib.sha256(original).hexdigest(), 'workers': [1, 8],
                                    'complete_output_identical': True})
                    print('PASS', name, 'root blocked; complete output identical with 1/8 workers')
        # These settings hung the older uniform_real implementation, so never
        # invoke the baseline for them. Verify the bounded repair independently.
        for offset in (-2, 2):
            for grass in ('missing', 'mini'):
                name = f'fixed_jitter_{offset:+d}_{grass}'
                ini, world = root / (name + '.ini'), root / (name + '.esm')
                ini.write_text(CONFIG.format(mesh=1, scale_vegetation=0, grass=grass,
                                              jitter_min=offset, jitter_max=offset), encoding='utf-8')
                world.write_bytes(fixture('ex_rock_test', 'x/rock.nif', 510, 1024))
                one = run(candidate, ini, world, root / (name + '_w1.esp'), openmw, 1)
                eight = run(candidate, ini, world, root / (name + '_w8.esp'), openmw, 8)
                assert one == eight, f'{name}: fixed jitter output changed with worker count'
                values = positions(one)
                assert values, f'{name}: empty output'
                assert (512 + offset, 1024 + offset) not in values, f'{name}: root intersects rock'
                assert (1024 + offset, 1024 + offset) in values, f'{name}: fixed offset missing'
                assert all(x % 512 == offset % 512 and y % 512 == offset % 512 for x, y in values), f'{name}: jitter did not equal fixed setting'
                fixed_results.append({'case': name, 'fixed_offset': offset, 'references': len(values),
                                      'sha256': hashlib.sha256(one).hexdigest(), 'workers': [1, 8],
                                      'candidate_outputs_identical': True,
                                      'baseline_not_run': 'Nonzero equal jitter range hangs in 0.6.15'})
                print('PASS', name, 'terminated; fixed offset and root protection correct with 1/8 workers')
    for executable, digest in executable_hashes.items():
        assert hashlib.sha256(Path(executable).read_bytes()).hexdigest() == digest, 'Executable changed while tests ran'
    report = {'scope': 'Targeted root-width and malformed legacy-radius subcell regression',
              'executables_sha256': executable_hashes,
              'cases': results, 'case_count': len(results), 'complete_output_comparisons': 2 * len(results),
              'fixed_jitter_candidate_cases': fixed_results, 'fixed_jitter_case_count': len(fixed_results)}
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(f'Clearance bucket regression PASS: {len(results)} baseline cases, {2 * len(results)} complete-output comparisons; {len(fixed_results)} candidate-only fixed-jitter cases.')


if __name__ == '__main__':
    main()
