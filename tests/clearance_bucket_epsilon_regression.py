"""Keep epsilon-contact candidates when subcell bounds end just below zero.

Requires baseline and candidate smoke executables. This is a small actual-ESP
regression; it deliberately uses zero/tiny root footprints, not default density.
"""
import argparse
import hashlib
import json
from pathlib import Path
import tempfile

import clearance_bucket_regression as fixture


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('baseline', type=Path)
    parser.add_argument('candidate', type=Path)
    parser.add_argument('--report', type=Path)
    args = parser.parse_args()
    executables = [args.baseline.resolve(), args.candidate.resolve()]
    hashes = {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in executables}
    results = []
    with tempfile.TemporaryDirectory(prefix='mwgc_bucket_epsilon_') as directory:
        root = Path(directory)
        meshes = root / 'data/meshes/x'
        meshes.mkdir(parents=True)
        (meshes / 'mini.nif').write_bytes(fixture.quad_nif([(-.1, 0, 0), (.1, 0, 0), (.1, 0, .5), (-.1, 0, .5)]))
        (meshes / 'rock.nif').write_bytes(fixture.quad_nif([(0, -64, -32), (0, 64, -32), (0, 64, 128), (0, -64, 128)], explicit=True))
        cfg = root / 'openmw.cfg'
        cfg.write_text(f'data="{root / "data"}"\n', encoding='utf-8')
        for label, footprint, margin, plane_x in [
            ('zero_root', 0, 0, -2e-8),
            ('tiny_root', 1e-8, 0, -3e-8),
            ('tiny_margin', 0, 1e-8, -3e-8),
        ]:
            world = root / (label + '.esm')
            world.write_bytes(fixture.fixture('ex_rock_test', 'x/rock.nif', plane_x, 1024))
            configuration = fixture.CONFIG.format(mesh=1, scale_vegetation=0, grass='mini', jitter_min=0, jitter_max=0)
            configuration = configuration.replace('bLawnmowerDeepClean=0', 'bLawnmowerDeepClean=1')
            configuration = configuration.replace('fLawnmowerGeneratedFootprint=10', f'fLawnmowerGeneratedFootprint={footprint}')
            configuration = configuration.replace('fLawnmowerPatchFootprint=14', f'fLawnmowerPatchFootprint={footprint}')
            configuration += f'fSolidClearance0={margin}\n'
            ini = root / (label + '.ini')
            ini.write_text(configuration, encoding='utf-8')
            baseline = fixture.run(executables[0], ini, world, root / (label + '_baseline.esp'), cfg, 1)
            old_positions = fixture.positions(baseline)
            assert (0.0, 1024.0) not in old_positions, label + ': baseline did not retain epsilon contact'
            assert (512.0, 1024.0) in old_positions, label + ': baseline clear probe missing'
            for workers in (1, 8):
                candidate = fixture.run(executables[1], ini, world, root / (label + f'_w{workers}.esp'), cfg, workers)
                new_positions = fixture.positions(candidate)
                equal = baseline == candidate
                result = {'case': label, 'workers': workers, 'plane_x': fixture.f32(plane_x),
                          'root_footprint': footprint, 'solid_margin': margin,
                          'baseline_references': len(old_positions), 'candidate_references': len(new_positions),
                          'baseline_probe_cut': (0.0, 1024.0) not in old_positions,
                          'candidate_probe_cut': (0.0, 1024.0) not in new_positions,
                          'complete_output_identical': equal,
                          'baseline_sha256': hashlib.sha256(baseline).hexdigest(),
                          'candidate_sha256': hashlib.sha256(candidate).hexdigest()}
                results.append(result)
                print(('PASS' if equal else 'FAIL'), label, workers, 'workers:',
                      'baseline', len(old_positions), 'candidate', len(new_positions),
                      'new probe cut', result['candidate_probe_cut'], flush=True)
    for path, digest in hashes.items():
        assert hashlib.sha256(Path(path).read_bytes()).hexdigest() == digest, 'Executable changed during test'
    report = {'executables_sha256': hashes, 'results': results,
              'passed': all(result['complete_output_identical'] for result in results)}
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    assert report['passed'], 'Epsilon-contact subcell pruning changed complete output'
    print('Clearance bucket epsilon regression PASS: 3 cases, 6 complete-output comparisons.')


if __name__ == '__main__':
    main()
