"""Exercise actual Generator world-input selection against the 0.6.16 binary.

Usage: python startup_input_smoke.py BASELINE_SMOKE OPTIMIZED_SMOKE --report FILE
Optional --benchmark-references N (200000..1000000) adds a bounded, synthetic
startup measurement. Timings are not a forecast for an installed modlist.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import struct
import subprocess
import tempfile
import time

import performance_equivalence as f


def sha(path):
    digest = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(block)
    return digest.hexdigest()


def header_masters(data):
    assert data[:4] == b'TES3', 'missing TES3 header'
    end = 16 + struct.unpack_from('<I', data, 4)[0]
    assert end <= len(data), 'truncated TES3 header'
    result, pending, cursor = [], None, 16
    while cursor < end:
        assert cursor + 8 <= end, 'truncated header subrecord'
        tag, size = data[cursor:cursor + 4], struct.unpack_from('<I', data, cursor + 4)[0]
        cursor += 8
        assert cursor + size <= end, 'header subrecord exceeds TES3'
        payload = data[cursor:cursor + size]
        cursor += size
        if tag == b'MAST':
            assert pending is None and payload.endswith(b'\0'), 'invalid master name/order'
            pending = payload[:-1].decode('utf-8')
        elif tag == b'DATA' and pending is not None:
            assert size == 8, 'invalid master size'
            result.append((pending, struct.unpack('<Q', payload)[0]))
            pending = None
    assert cursor == end and pending is None, 'incomplete master pair'
    return result


def settings(by_id=False):
    global_settings = {'bLawnmower': 1, 'bLawnmowerMeshClearance': 1,
        'bLawnmowerDeepClean': 1, 'bLawnmowerArchitectureClearance': 1,
        'bLawnmowerStaticFootprint': 1, 'fLawnmowerStaticFootprintPadding': 12,
        'fLawnmowerGeneratedFootprint': 10, 'iZPositionModifier': 0}
    profile = {'bPlaceGrass': 1, 'iGap': 128, 'sChance0': 100,
        ('sId0' if by_id else 'sMesh0'): ('fixture_tuft' if by_id else 'x/short.nif'),
        'fMinHeight': -1000, 'fMaxHeight': 1000, 'fMaximumAngle': 180,
        'fPosMin': 0, 'fPosMax': 0, 'fSclMin': 1, 'fSclMax': 1}
    sections = [('global', global_settings), ('grass_tex', profile),
        ('grass_tex:Leaked Cell', dict(profile, iGap=256)),
        ('grass_tex:Leaked Region', dict(profile, iGap=512))]
    return ''.join('[' + name + ']\n' + ''.join(str(k) + '=' + str(v) + '\n'
        for k, v in values.items()) for name, values in sections)


class Fixture:
    def __init__(self, root):
        self.root = root
        self.data = root / 'data'
        self.installed = root / 'installed'
        self.installed.mkdir(parents=True)
        meshes = self.data / 'meshes' / 'x'
        meshes.mkdir(parents=True)
        shape = lambda x, y, z: [(-x, -y, z), (x, -y, z), (x, y, z), (-x, y, z)]
        (meshes / 'rock.nif').write_bytes(f.static['nif'](shape(300, 180, 180)))
        (meshes / 'rock_huge.nif').write_bytes(f.static['nif'](shape(1600, 1200, 180)))
        (meshes / 'tree.nif').write_bytes(f.architecture['nif'](shape(180, 180, 200), explicit=True))
        for name, height in [('short', 30), ('tall', 400)]:
            (meshes / (name + '.nif')).write_bytes(f.static['nif'](
                [(-5, 0, 0), (5, 0, 0), (5, 0, height), (-5, 0, height)]))
        self.world = self.data / 'world.esm'
        world = f.header() + f.ltex(0, 'grass_tex', 'grass.dds')
        world += f.static['obj']('ex_fixture_rock', 'x/rock.nif')
        world += f.static['obj']('flora_tree_fixture', 'x/tree.nif')
        world += f.static['obj']('fixture_tuft', 'x/short.nif')
        refs = f.ref(1, 'ex_fixture_rock', 2048, 2048) + f.ref(2, 'flora_tree_fixture', 6144, 2048)
        world += f.cell(0, 0, refs, 'World Cell', 'World Region') + f.land(0, 0)
        self.world.write_bytes(world)
        self.ground = self.installed / 'previous.esp'
        self.ground.write_bytes(self.intrusive_groundcover())
        self.placement = root / 'placement-only.esp'
        self.placement.write_bytes(f.header('world.esm') + f.static['obj']('fixture_tuft', 'x/tall.nif'))
        self.ini = root / 'mesh.ini'
        self.ini.write_text(settings(), encoding='utf-8')
        self.by_id = root / 'id.ini'
        self.by_id.write_text(settings(True), encoding='utf-8')
        self.cfg = self.configuration('normal')

    def intrusive_groundcover(self):
        # Every kind of accidental world contribution has an observable effect:
        # terrain height, selectors, rock model replacement and cutting refs.
        terrain = f.rec('LAND', f.sub('INTV', f.pack('ii', 0, 0))
            + f.sub('VHGT', f.pack('f', 32) + bytes(65 * 65) + bytes(3))
            + f.sub('VTEX', f.pack('256H', *([1] * 256))))
        refs = f.ref(10, 'nograss_medium', 4096, 4096, 700)
        refs += f.ref(11, 'ex_fixture_rock', 6144, 6144, 700)
        refs += f.ref(12, 'fixture_tuft', 512, 512, 700)
        return (f.header('world.esm') + f.ltex(0, 'grass_tex', 'grass.dds')
            + f.static['obj']('fixture_tuft', 'x/tall.nif')
            + f.static['obj']('ex_fixture_rock', 'x/rock_huge.nif')
            + f.static['obj']('nograss_medium', 'x/short.nif')
            + f.cell(0, 0, refs, 'Leaked Cell', 'Leaked Region') + terrain)

    def configuration(self, name, overlap=False, extra_data=(), ground=True):
        cfg = self.root / (name + '.cfg')
        data = [self.data, *extra_data, self.installed]
        text = ''.join('data="' + str(path) + '"\n' for path in data)
        text += 'content=world.esm\n'
        if overlap:
            text += 'content=previous.esp\n'
        if ground:
            text += 'groundcover=previous.esp\n'
        cfg.write_text(text, encoding='utf-8')
        return cfg


class Runs:
    def __init__(self, root, baseline, optimized):
        self.root, self.baseline, self.optimized = root, baseline, optimized
        self.runs = []
        self.checks = []

    def check(self, condition, description):
        assert condition, description
        self.checks.append(description)
        print('PASS', description, flush=True)

    def run(self, name, exe, fixture, inputs, ini=None, cfg=None, output=None, regenerate=None):
        output = output or self.root / (name + '.esp')
        output.parent.mkdir(parents=True, exist_ok=True)
        log = self.root / (name + '.log')
        env = dict(os.environ)
        for key in ('MWGC_TEST_WRITE_CONTROL', 'MWGC_TEST_SEED', 'MWGC_TEST_REGENERATE', 'MWGC_TEST_LOG'):
            env.pop(key, None)
        env.update(MWGC_TEST_LOG=str(log), MWGC_TEST_SEED='42', MWGC_WORKERS='1',
            MWGC_DISABLE_MODEL_CACHE='1', MWGC_DISABLE_CELL_CACHE='1',
            MWGC_MODEL_CACHE_DIR=str(self.root / 'unused-model-cache'),
            MWGC_CELL_CACHE_DIR=str(self.root / 'unused-cell-cache'))
        if regenerate is not None:
            env['MWGC_TEST_REGENERATE'] = str(regenerate)
        input_info = [{'name': str(p.relative_to(fixture.root)), 'bytes': p.stat().st_size,
            'sha256': sha(p)} for p in inputs]
        # An explicit empty argument exercises manual input selection with no
        # associated OpenMW config; None retains the fixture's normal config.
        selected_cfg = fixture.cfg if cfg is None else cfg
        argv = [str(exe), str(ini or fixture.ini), str(inputs[0]), str(output), str(selected_cfg)]
        argv += [str(p) for p in inputs[1:]]
        start = time.perf_counter()
        done = subprocess.run(argv, env=env, capture_output=True, text=True, timeout=180)
        elapsed = time.perf_counter() - start
        text = log.read_text(encoding='utf-8') if log.exists() else ''
        assert done.returncode == 0, name + ':\n' + done.stdout + done.stderr + '\n' + text[-6000:]
        assert output.stat().st_size < 20 * 1024 * 1024, 'bounded smoke output exceeded 20 MiB'
        data = output.read_bytes()
        references, statics = f.read_references(data)
        assert len(references) > 500, name + ': fixture produced too little output'
        stages = {stage: float(seconds) for stage, seconds in
            re.findall(r'Timing: (.+?) = ([0-9.]+) seconds', text)}
        resolution = re.search(r'Lawnmower reference resolution: (\d+) entries, (\d+) superseded, '
            r'(\d+) deleted winners, (\d+) moved winners, (\d+) active references, (\d+) invalid MAST', text)
        assert resolution and 'object clearance index' in stages, name + ': missing stage/reference evidence'
        selection = re.search(r'World inputs: (\d+) plugins; excluded (\d+) groundcover-only inputs '
            r'and (\d+) output/target inputs', text)
        info = {'name': name, 'seconds': elapsed, 'stages_seconds': stages,
            'bytes': len(data), 'sha256': hashlib.sha256(data).hexdigest(),
            'references': len(references), 'statics': statics, 'inputs': input_info,
            'seed': 42, 'workers': 1, 'caches': 'disabled', 'file_logging': True,
            'reference_resolution': dict(zip(('entries', 'superseded', 'deleted_winners', 'moved_winners',
                'active_references', 'invalid_master_slots'), map(int, resolution.groups()))),
            'world_selection': None if not selection else dict(zip(('world_plugins', 'excluded_groundcover',
                'excluded_output_or_target'), map(int, selection.groups()))),
            'placement_only_files': len(re.findall(r'Reading placement definitions only:', text)),
            'input_role_fallback': 'Groundcover input filtering disabled:' in text,
            'log_sha256': sha(log)}
        self.runs.append(info)
        return data, references, info

    def selection(self, info, world, ground=0, target=0, entries=None):
        self.check(info['world_selection'] == {'world_plugins': world, 'excluded_groundcover': ground,
            'excluded_output_or_target': target}, info['name'] + ': exact world/skip counts')
        if entries is not None:
            self.check(info['reference_resolution']['entries'] == entries,
                info['name'] + ': excluded references were never loaded into the world')

    def safe_rock(self, refs, description):
        self.check(not any(abs(x - 2048) < 299.9 and abs(y - 2048) < 179.9
            for x, y, *_ in refs), description + ': real rock root exclusion retained')


def regression(runs, case):
    old_world, _, _ = runs.run('old-world-only', runs.baseline, case, [case.world])
    old_all, _, _ = runs.run('old-intrusive-all', runs.baseline, case, [case.world, case.ground])
    new_all, refs, info = runs.run('new-installed-copy', runs.optimized, case, [case.world, case.ground])
    runs.check(new_all == old_world, 'installed previous output excluded: complete ESP equals old world-only control')
    runs.check(old_all != old_world, 'intrusive groundcover changes old output: exclusion fixture is effective')
    runs.selection(info, 1, ground=1, entries=2)
    runs.safe_rock(refs, 'installed-copy exclusion')
    runs.check(info['placement_only_files'] == 0, 'mesh placement skips excluded plugin payloads entirely')

    id_outputs = []
    for ground_first in (False, True):
        order = 'ground-first' if ground_first else 'world-first'
        inputs = [case.ground, case.world] if ground_first else [case.world, case.ground]
        control = [case.placement, case.world] if ground_first else [case.world, case.placement]
        old, _, _ = runs.run('old-id-' + order, runs.baseline, case, control, ini=case.by_id)
        new, refs, info = runs.run('new-id-' + order, runs.optimized, case, inputs, ini=case.by_id)
        runs.check(new == old, 'ById ' + order + ': exact ESP equals placement-only STAT control')
        runs.selection(info, 1, ground=1, entries=2)
        runs.check(info['placement_only_files'] == 1, 'ById ' + order + ': excluded STAT definitions read separately')
        runs.safe_rock(refs, 'ById ' + order)
        id_outputs.append(new)
    runs.check(id_outputs[0] != id_outputs[1], 'ById metadata ordering changes real clearance output; precedence is exercised')

    overlap = case.configuration('overlap', overlap=True)
    old, _, _ = runs.run('old-overlap', runs.baseline, case, [case.world, case.ground], cfg=overlap)
    new, _, info = runs.run('new-overlap', runs.optimized, case, [case.world, case.ground], cfg=overlap)
    runs.check(new == old and new != old_world, 'content plus groundcover membership retains world contribution exactly')
    runs.selection(info, 2, entries=5)

    lower = case.root / 'lower'
    lower.mkdir()
    other_provider = lower / case.ground.name
    shutil.copyfile(case.ground, other_provider)
    provider_cfg = case.configuration('providers', extra_data=(lower,))
    old, _, _ = runs.run('old-other-provider', runs.baseline, case, [case.world, other_provider], cfg=provider_cfg)
    new, _, info = runs.run('new-other-provider', runs.optimized, case, [case.world, other_provider], cfg=provider_cfg)
    runs.check(new == old and new != old_world, 'explicit different provider with same basename remains a world input')
    runs.selection(info, 2, entries=5)

    own_output = case.root / 'new-output' / 'previous.esp'
    own_output.parent.mkdir()
    shutil.copyfile(case.ground, own_output)
    new, refs, info = runs.run('new-own-output', runs.optimized, case, [case.world, own_output], output=own_output)
    runs.check(new == old_world, 'exact output input excluded before generation; previous output replaced successfully')
    runs.selection(info, 1, target=1, entries=2)
    runs.safe_rock(refs, 'self-output exclusion')

    target = case.root / 'repair-target.esp'
    shutil.copyfile(case.ground, target)
    before = sha(target)
    old, _, _ = runs.run('old-regenerate-control', runs.baseline, case, [case.world], regenerate=target)
    new, refs, info = runs.run('new-regenerate-target', runs.optimized, case, [case.world, target], regenerate=target)
    runs.check(new == old, 'Regenerate separately loaded target never enters world; complete ESP equals control')
    runs.check(sha(target) == before, 'Regenerate leaves separate source target unchanged')
    runs.selection(info, 1, target=1, entries=2)
    runs.safe_rock(refs, 'Regenerate target exclusion')

    # A groundcover-only ESM may define a configured ObjectId even though its
    # CELL/LAND records must stay outside the world. Retain its MAST without
    # restoring its scenery. Equal-sized, same-named STAT-only control isolates
    # the dependency/header effect from excluded terrain/reference effects.
    esm_ground = case.installed / 'definitions.esm'
    esm_control = case.root / 'esm-control' / esm_ground.name
    esm_control.parent.mkdir()
    esm_payload = case.intrusive_groundcover() + f.static['obj']('esm_only_tuft', 'x/tall.nif')
    control_payload = f.header('world.esm') + f.static['obj']('esm_only_tuft', 'x/tall.nif')
    padding = len(esm_payload) - len(control_payload) - 16
    assert padding >= 0, 'ESM control cannot be padded to the source size'
    esm_ground.write_bytes(esm_payload)
    esm_control.write_bytes(control_payload + f.rec('JUNK', bytes(padding)))
    esm_before = {path: sha(path) for path in (esm_ground, esm_control)}
    esm_cfg = case.root / 'esm-groundcover.cfg'
    esm_cfg.write_text('data="' + str(case.data) + '"\ndata="' + str(case.installed)
        + '"\ncontent=world.esm\ngroundcover=definitions.esm\n', encoding='utf-8')
    esm_ini = case.root / 'esm-id.ini'
    esm_ini.write_text(settings(True).replace('sId0=fixture_tuft', 'sId0=esm_only_tuft'), encoding='utf-8')
    old, _, _ = runs.run('old-id-esm-control', runs.baseline, case, [case.world, esm_control], ini=esm_ini, cfg=esm_cfg)
    new, refs, info = runs.run('new-id-esm-groundcover', runs.optimized, case, [case.world, esm_ground], ini=esm_ini, cfg=esm_cfg)
    runs.check(new == old, 'ById excluded ESM: complete ESP equals equal-sized STAT-only master control')
    runs.check(header_masters(new) == [('world.esm', case.world.stat().st_size),
        ('definitions.esm', esm_ground.stat().st_size)], 'ById excluded ESM: original ordered master names and sizes retained')
    runs.check(info['statics'] == 0, 'ById excluded ESM: external ObjectId is not silently replaced by a copied STAT')
    runs.selection(info, 1, ground=1, entries=2)
    runs.check(info['placement_only_files'] == 1, 'ById excluded ESM: definitions-only reader supplies the placement model')
    runs.safe_rock(refs, 'ById excluded ESM')
    runs.check(all(sha(path) == digest for path, digest in esm_before.items()),
        'excluded ESM and STAT-only ESM control remain unchanged')

    own_esm = case.root / 'own-output.esm'
    shutil.copyfile(case.ground, own_esm)
    new, _, info = runs.run('new-own-esm-output', runs.optimized, case, [case.world, own_esm], output=own_esm)
    runs.check(new == old_world, 'ESM output input: complete ESP equals world-only control without a self master')
    runs.check(header_masters(new) == [('world.esm', case.world.stat().st_size)],
        'ESM output input: exact output is excluded from dependency assembly')
    runs.selection(info, 1, target=1, entries=2)

    esm_target = case.root / 'repair-target.esm'
    shutil.copyfile(case.ground, esm_target)
    esm_target_before = sha(esm_target)
    old, _, _ = runs.run('old-regenerate-esm-control', runs.baseline, case, [case.world], regenerate=esm_target)
    new, _, info = runs.run('new-regenerate-esm-target', runs.optimized, case, [case.world, esm_target], regenerate=esm_target)
    runs.check(new == old, 'Regenerate ESM target: complete ESP equals separately loaded target control')
    runs.check(header_masters(new) == [('world.esm', case.world.stat().st_size)],
        'Regenerate ESM target: separately loaded target is excluded from master list')
    runs.check(sha(esm_target) == esm_target_before, 'Regenerate ESM target: source bytes remain unchanged')
    runs.selection(info, 1, target=1, entries=2)

    # The INI resource-path setting belongs to mesh clearance. A disabled
    # feature must not make an otherwise explicit manual input list depend on
    # a stale/missing optional OpenMW configuration.
    manual_ini = case.root / 'manual-clearance-off.ini'
    manual_ini.write_text(settings().replace('bLawnmowerMeshClearance=1', 'bLawnmowerMeshClearance=0')
        .replace('[global]\n', '[global]\nsLawnmowerOpenMWConfig=' + str(case.root / 'missing-openmw.cfg') + '\n', 1),
        encoding='utf-8')
    old, _, _ = runs.run('old-manual-stale-config-off', runs.baseline, case, [case.world, case.ground], ini=manual_ini, cfg='')
    new, _, info = runs.run('new-manual-stale-config-off', runs.optimized, case, [case.world, case.ground], ini=manual_ini, cfg='')
    runs.check(new == old, 'manual mesh-clearance off: stale optional INI config is ignored with exact prior output')
    runs.selection(info, 2, entries=5)

    # The legacy flat importer cannot prove exclusive roles across config
    # chains, alternate valid key syntax or unhandled provider precedence.
    # All four formerly removed real world data from an explicit input list.
    child = case.root / 'role-child'
    child.mkdir()
    (child / 'openmw.cfg').write_text('content=previous.esp\n', encoding='utf-8')
    local = case.root / 'role-local'
    local.mkdir()
    shutil.copyfile(case.ground, local / case.ground.name)
    base_config = case.cfg.read_text(encoding='utf-8')
    role_cases = {
        'chain-content': base_config + 'config="' + str(child) + '"\n',
        'spaced-content': base_config + '  content = previous.esp  \n',
        'local-provider': base_config + 'data-local="' + str(local) + '"\n',
        'relative-provider': base_config + 'data=role-local\n'}
    for name, text in role_cases.items():
        cfg = case.root / ('role-' + name + '.cfg')
        cfg.write_text(text, encoding='utf-8')
        inputs = [case.world, case.ground]
        old, _, _ = runs.run('old-role-' + name, runs.baseline, case, inputs, cfg=cfg)
        target_count = 0
        output = None
        if name == 'chain-content':
            # Uncertain membership must not undo exact output-file protection.
            output = case.root / 'role-own-output.esp'
            shutil.copyfile(case.ground, output)
            inputs = [*inputs, output]
            target_count = 1
        new, _, info = runs.run('new-role-' + name, runs.optimized, case, inputs, cfg=cfg, output=output)
        runs.check(new == old and new != old_world,
            'uncertain roles ' + name + ': complete ESP retains prior explicit world inputs')
        runs.selection(info, 2, target=target_count, entries=5)
        runs.check(info['input_role_fallback'], 'uncertain roles ' + name + ': conservative fallback is logged')


def benchmark(runs, case, count):
    # Stream small batches instead of creating a million-element Python list.
    # Benign previous grass contributes neither cutting IDs nor LAND overrides,
    # so every variant must produce the same whole ESP. Content overlap keeps
    # all references in one new-generator run, isolating indexing improvements
    # from the separate exclusive-groundcover input correction.
    name = 'previous_grs_tuft'
    prefix = f.header('world.esm') + f.static['obj'](name, 'x/short.nif')
    cell_prefix = f.sub('NAME', f.st('World Cell')) + f.sub('DATA', f.pack('iii', 0, 0, 0))
    unit_size = len(f.ref(1, name, 0, 0))
    with case.ground.open('wb') as out:
        out.write(prefix + b'CELL' + f.pack('III', len(cell_prefix) + count * unit_size, 0, 0) + cell_prefix)
        for start in range(0, count, 4096):
            out.write(b''.join(f.ref(i + 1, name, float((i % 64) * 128), float(((i // 64) % 64) * 128))
                for i in range(start, min(start + 4096, count))))
    results = []
    world_cfg = case.configuration('benchmark-world-all', overlap=True)
    for variant, exe, inputs in [('old-all', runs.baseline, [case.world, case.ground]),
        ('new-all', runs.optimized, [case.world, case.ground]),
        ('new-world-all', runs.optimized, [case.world, case.ground]),
        ('old-world-only', runs.baseline, [case.world])]:
        data, refs, info = runs.run('benchmark-' + variant, exe, case, inputs,
            cfg=world_cfg if variant == 'new-world-all' else None)
        results.append((data, info))
        runs.safe_rock(refs, 'benchmark ' + variant)
        print('MEASURE', variant, format(info['seconds'], '.3f'), 'seconds,',
            info['reference_resolution']['entries'], 'loaded references', flush=True)
    runs.check(all(row[0] == results[0][0] for row in results),
        'benign large-grass benchmark: complete ESP bytes equal across all four controls')
    runs.check(results[0][1]['reference_resolution']['entries'] == count + 2,
        'large-grass baseline actually loads every synthetic reference')
    runs.selection(results[1][1], 1, ground=1, entries=2)
    runs.selection(results[2][1], 2, entries=count + 2)
    return {'synthetic_grass_references': count, 'input_bytes': case.ground.stat().st_size,
        'input_sha256': sha(case.ground), 'complete_esp_equality': True,
        'runs': [info for _, info in results],
        'scope': 'Single logged process run per variant; caches disabled; no full-modlist runtime prediction.'}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('baseline', type=Path)
    parser.add_argument('optimized', type=Path)
    parser.add_argument('--report', type=Path)
    parser.add_argument('--benchmark-references', type=int, default=0)
    args = parser.parse_args()
    if args.benchmark_references and not 200000 <= args.benchmark_references <= 1000000:
        parser.error('--benchmark-references must be 200000..1000000, or zero to omit')
    source_names = ('startup_input_smoke.py', 'performance_equivalence.py',
        'static_footprint_smoke.py', 'architecture_generator_smoke.py')
    sources = {name: sha(Path(__file__).with_name(name)) for name in source_names}
    executables = {name: {'path': str(path.resolve()), 'sha256': sha(path), 'bytes': path.stat().st_size}
        for name, path in [('baseline', args.baseline), ('optimized', args.optimized)]}
    report = {'scope': 'Synthetic actual Generator startup input-role regression; exact full-output controls, no installed-modlist claim',
        'host': {'platform': platform.platform(), 'python': platform.python_version()},
        'test_sources': sources, 'executables': executables}
    with tempfile.TemporaryDirectory(prefix='mwgc-startup-') as directory:
        root = Path(directory)
        fixture = Fixture(root / 'fixture')
        runs = Runs(root, args.baseline.resolve(), args.optimized.resolve())
        original = {path: sha(path) for path in (fixture.world, fixture.ground, fixture.placement)}
        regression(runs, fixture)
        runs.check(all(sha(path) == digest for path, digest in original.items()),
            'world, installed groundcover and placement-only control inputs unchanged')
        if args.benchmark_references:
            report['benchmark'] = benchmark(runs, fixture, args.benchmark_references)
        report.update(runs=runs.runs, checks=runs.checks)
    assert all(sha(Path(__file__).with_name(name)) == digest for name, digest in sources.items()), 'test source changed during run'
    assert all(sha(info['path']) == info['sha256'] for info in executables.values()), 'executable changed during run'
    report.update(status='PASS', check_count=len(report['checks']))
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print('Startup input smoke:', report['check_count'], 'checks passed;', len(report['runs']), 'actual Generator runs', flush=True)


if __name__ == '__main__':
    main()
