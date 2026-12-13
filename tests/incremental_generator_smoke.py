"""Validate real Generator checkpoint dependencies against uncached output.

Usage: python incremental_generator_smoke.py OPTIMIZED_SMOKE [--report FILE]
Uses bounded synthetic ESP/NIF fixtures, not the user's installed modlist.
Every invalidation case compares the complete ESP bytes with a fresh run whose
model and cell caches are disabled. Logs must prove that reuse actually happened.
"""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import time

import performance_equivalence as fixture

pack, sub, rec, st, ref = fixture.pack, fixture.sub, fixture.rec, fixture.st, fixture.ref


def native_records(data):
    cursor = 0
    while cursor < len(data):
        assert cursor + 16 <= len(data)
        size = struct.unpack_from('<I', data, cursor + 4)[0]
        end = cursor + 16 + size
        assert end <= len(data)
        yield data[cursor:cursor+4], data[cursor+16:end], data[cursor:end]
        cursor = end
    assert cursor == len(data)


def native_subrecords(data):
    cursor = 0
    while cursor < len(data):
        assert cursor + 8 <= len(data)
        size = struct.unpack_from('<I', data, cursor + 4)[0]
        end = cursor + 8 + size
        assert end <= len(data)
        yield data[cursor:cursor+4], data[cursor+8:end]
        cursor = end
    assert cursor == len(data)


def grid_of(kind, data):
    for tag, value in native_subrecords(data):
        if kind == b'LAND' and tag == b'INTV':
            return struct.unpack('<ii', value)
        if kind == b'CELL' and tag == b'DATA' and len(value) == 12:
            flags, x, y = struct.unpack('<iii', value)
            return x, y
    return None


def reduced_config():
    # Hundreds of placements per texture still sample borders, rotations,
    # jitter, clumps and patch composition, with a short end-to-end test budget.
    text = fixture.config_text('clumps_blending_patches')
    text = re.sub(r'(?m)^iGap=(\d+)$', lambda m: 'iGap='+str(int(m[1])*2), text)
    return text.replace('iPatchGap0=80', 'iPatchGap0=160')


class Scenario:
    def __init__(self, root, exe):
        self.root, self.exe = root, exe
        self.base, self.patch, self.cfg, self.shapes = fixture.make_fixture(root, mixed=True)
        self.ini = root / 'generator.ini'
        self.ini.write_text(reduced_config(), encoding='utf-8')
        # These cells fall outside all local dependencies. Geometry-only local
        # changes must not force their candidate generation to run again.
        with self.base.open('ab') as out:
            for x in (-8, 8):
                out.write(fixture.cell(x, 0, b'', '', 'Far Region') + fixture.land(x, 0, True))
        self.original = {p: p.read_bytes() for p in root.rglob('*') if p.is_file()}
        self.cache = root/'cell-cache'
        self.model_cache = root/'model-cache'
        self.number = 0
        self.results = []

    def restore(self):
        # Restore only fixture files; preserve the checkpoint history under test.
        for directory in (self.root/'data', self.root/'override'):
            if directory.exists():
                for p in directory.rglob('*'):
                    if p.is_file() and p not in self.original:
                        p.unlink()
        for p, data in self.original.items():
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)

    def run(self, name, cached, seed=42, workers=4, control=None, sentinel=None, regenerate=None):
        self.number += 1
        output = self.root / f'{self.number:03d}-{name}.esp'
        log = self.root / f'{self.number:03d}-{name}.log'
        if sentinel is not None:
            output.write_bytes(sentinel)
        env = dict(os.environ)
        for key in ('MWGC_TEST_WRITE_CONTROL','MWGC_TEST_SEED','MWGC_TEST_REGENERATE','MWGC_TEST_LOG'):
            env.pop(key, None)
        env.update(MWGC_WORKERS=str(workers), MWGC_TEST_SEED=str(seed), MWGC_TEST_LOG=str(log),
                   MWGC_DISABLE_MODEL_CACHE='0' if cached else '1',
                   MWGC_DISABLE_CELL_CACHE='0' if cached else '1',
                   MWGC_MODEL_CACHE_DIR=str(self.model_cache), MWGC_CELL_CACHE_DIR=str(self.cache))
        if control:
            env['MWGC_TEST_WRITE_CONTROL'] = control
        if regenerate:
            env['MWGC_TEST_REGENERATE'] = str(regenerate)
        start = time.perf_counter()
        result = subprocess.run([str(self.exe),str(self.ini),str(self.base),str(output),str(self.cfg),str(self.patch)],
                                env=env, capture_output=True, text=True, timeout=90)
        elapsed = time.perf_counter()-start
        assert result.returncode == 0, f'{name}: generator failed\n{result.stdout}\n{result.stderr}\n'+(log.read_text()[-4000:] if log.exists() else '')
        data = output.read_bytes()
        text = log.read_text(encoding='utf-8')
        counts = re.search(r'Incremental generation: (\d+) reused source cells, (\d+) generated; (\d+) misses, (\d+) invalid entries, (\d+) decoded payload failures, (\d+) stored',text)
        info = {'name':name,'seconds':elapsed,'bytes':len(data),'sha256':hashlib.sha256(data).hexdigest(),
                'cached':cached,'seed':seed,'workers':workers}
        if counts:
            info.update(dict(zip(('reused','generated','misses','invalid','decode_failures','stored'),map(int,counts.groups()))))
        reused = re.findall(r'Reused unchanged source cell ([^:]+):',text)
        info['reused_coordinates'] = reused
        model_counts = re.search(r'Solid clearance model summary: .*?; (\d+) parsed, (\d+) persistent cache hits', text)
        if model_counts:
            info['models_parsed'], info['model_cache_hits'] = map(int, model_counts.groups())
        self.results.append(info)
        if control and control.startswith('stop'):
            assert data == sentinel, f'{name}: cancellation changed the previous output'
            assert not list(self.root.glob('.mwgc-write-*')), f'{name}: output staging directory leaked'
            assert not Path(str(self.cache)+'.mwgc-cell-write-lock').exists(), f'{name}: cache writer lock leaked'
            info['old_output_preserved'] = True
        else:
            assert counts, f'{name}: no incremental result counters in log'
            refs, statics = fixture.read_references(data)
            assert len(refs)>1000 and statics>=2, f'{name}: empty or ineffective fixture'
            info.update(references=len(refs),statics=statics)
        return data, info, output

    def compare(self, name, mutation, seed=42, expect_selective=False, expect_changed=True):
        self.restore()
        mutation()
        cached, metrics, _ = self.run(name+'-cached',True,seed)
        fresh, control, _ = self.run(name+'-fresh',False,seed,workers=1)
        assert cached == fresh, f'{name}: cached output differs from fresh output; first differing offset '+str(next((i for i,(a,b) in enumerate(zip(cached,fresh)) if a!=b),min(len(cached),len(fresh))))
        assert metrics['generated']>0, f'{name}: changed dependency reused every source cell'
        if expect_selective:
            assert 0 < metrics['reused'] < 7, f'{name}: expected both selective reuse and regeneration, got {metrics}'
            assert any('-8' in s for s in metrics['reused_coordinates']), f'{name}: distant earlier cell was not reused'
        if expect_changed:
            assert cached != self.baseline, f'{name}: mutation did not affect the output; fixture is not meaningful'
        metrics['complete_bytes_equal_to_uncached'] = True
        print(f'PASS {name}: complete ESP equality; {metrics["reused"]} reused, {metrics["generated"]} regenerated; cached={metrics["seconds"]:.3f}s fresh={control["seconds"]:.3f}s',flush=True)
        return cached, metrics


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('optimized',type=Path)
    parser.add_argument('--report',type=Path)
    args=parser.parse_args()
    report={'scope':'Synthetic exact-output checkpoint invalidation and control-path tests; no installed-modlist claim',
            'executable_sha256':hashlib.sha256(args.optimized.read_bytes()).hexdigest(),
            'test_sources':{name:hashlib.sha256(Path(__file__).with_name(name).read_bytes()).hexdigest()
                            for name in ('incremental_generator_smoke.py','performance_equivalence.py','static_footprint_smoke.py','architecture_generator_smoke.py')},
            'cases':[]}
    with tempfile.TemporaryDirectory(prefix='mwgc-incremental-') as directory:
        case=Scenario(Path(directory),args.optimized.resolve())
        case.baseline, baseline, _=case.run('baseline-uncached',False)
        cold, cold_metrics, _=case.run('cold-cache',True)
        warm, warm_metrics, _=case.run('warm-cache',True,workers=8)
        assert case.baseline==cold==warm, 'unchanged inputs: complete ESP bytes differ across cold/warm/cache-disabled runs'
        assert cold_metrics['reused']==0 and cold_metrics['generated']==7 and cold_metrics['stored']==7, cold_metrics
        assert warm_metrics['reused']==7 and warm_metrics['generated']==0, warm_metrics
        assert warm_metrics.get('model_cache_hits',0)>0 and warm_metrics.get('models_parsed')==0, warm_metrics
        print('PASS unchanged cold/warm: all 7 source cells reused; complete ESP bytes match cache-disabled output',flush=True)

        def append_patch(data):
            case.patch.write_bytes(case.original[case.patch]+data)

        def move_rock():
            append_patch(fixture.cell(0,0,ref(0x01000002,'ex_rock_mixed',4600,2300,0,0.75,1.4)))
        moved,_=case.compare('local_rock_transform',move_rock,expect_selective=True)
        refs,_=fixture.read_references(moved)
        cosine,sine=math.cos(0.75),math.sin(0.75)
        for x,y,*_ in refs:
            dx,dy=(x-4600)/1.4,(y-2300)/1.4
            # ESM static Z rotation is clockwise. This inverse projects roots
            # into the new visible rectangle independently of generator code.
            lx,ly=cosine*dx-sine*dy,sine*dx+cosine*dy
            assert not (abs(lx)<159.9 and abs(ly)<59.9), 'root under moved rotated visible rock surface'

        def change_rock_model():
            path=case.root/'data/meshes/x/rock_mixed.nif'
            stamp=path.stat().st_mtime_ns
            # Same vertex/triangle layout and file length, with changed footprint.
            rectangle=[(-280,-110,180),(280,-110,180),(280,110,180),(-280,110,180)]
            collision=[(-24,0,-30),(24,0,-30),(24,0,30),(-24,0,30)]
            data=fixture.static['nif'](rectangle,collision)
            assert len(data)==len(case.original[path])
            path.write_bytes(data);os.utime(path,ns=(stamp,stamp))
        case.compare('same_size_mtime_model_replacement',change_rock_model,expect_selective=True)

        def new_terrain():
            # This plugin supplies its own LTEX palette for its overriding LAND.
            append_patch(fixture.ltex(0,'grass_a','grass_a.dds')+fixture.ltex(1,'grass_b','grass_b.dds')+fixture.ltex(2,'road','road.dds')+fixture.land(0,0,True,True))
        case.compare('terrain_height',new_terrain)

        def local_palette():
            # Identical raw VTEX numbers acquire different meanings only in
            # this LAND provider's local palette.
            append_patch(fixture.ltex(0,'grass_b','grass_b.dds')+fixture.ltex(1,'grass_a','grass_a.dds')+fixture.ltex(2,'road','road.dds')+fixture.land(0,0,True,False))
        case.compare('plugin_local_ltex_palette',local_palette)
        case.compare('cell_region',lambda:append_patch(fixture.cell(-1,-1,b'','', 'East Region')))
        case.compare('cell_name',lambda:append_patch(fixture.cell(0,0,b'','Renamed Cell', None)))

        def edit_ini(old,new):
            text=case.ini.read_text();assert old in text;case.ini.write_text(text.replace(old,new))
        case.compare('ini_patch_mesh',lambda:edit_ini('sPatchMesh0_0=x/flower.nif','sPatchMesh0_0=x/grass.nif'))
        case.compare('ini_blend_allowlist',lambda:edit_ini('bBlendNeighborTextures=1','bBlendNeighborTextures=1\nsBlendNeighborAllow0=grass_b'))
        case.compare('ini_safety_padding',lambda:edit_ini('fLawnmowerStaticFootprintPadding=12','fLawnmowerStaticFootprintPadding=36'))
        previous_valid_output,_=case.compare('alternate_seed',lambda:None,seed=1234567)

        def supply_missing():
            (case.root/'data/meshes/x/missing.nif').write_bytes(fixture.static['nif']([(-200,-80,180),(200,-80,180),(200,80,180),(-200,80,180)]))
        case.compare('missing_model_now_available',supply_missing)

        def change_winner():
            replacement=case.root/'override/meshes/x/rock_mixed.nif';replacement.parent.mkdir(parents=True,exist_ok=True)
            replacement.write_bytes(fixture.static['nif']([(-300,-100,180),(300,-100,180),(300,100,180),(-300,100,180)]))
            case.cfg.write_text(case.original[case.cfg].decode()+'data="'+str(case.root/'override')+'"\n')
        case.compare('resource_winning_directory',change_winner,expect_selective=True)

        def add_neighbor():
            case.base.write_bytes(case.original[case.base]+fixture.cell(0,1,b'','Added Neighbor','East Region')+fixture.land(0,1,True,True))
        case.compare('new_source_cell_and_jitter_neighbor',add_neighbor)

        def remove_neighbor():
            case.base.write_bytes(b''.join(raw for kind,payload,raw in native_records(case.original[case.base]) if not(kind in (b'CELL',b'LAND') and grid_of(kind,payload)==(1,0))))
        case.compare('removed_source_cell_and_jitter_neighbor',remove_neighbor)

        # Corrupt every accumulated cell file so the next baseline run must
        # detect corruption, recompute and atomically replace those it needs.
        case.restore()
        entries=list(case.cache.glob('*.mwgc-cell'));assert entries
        for path in entries:
            data=bytearray(path.read_bytes());data[-1]^=0x80;path.write_bytes(data)
        recovered,metrics,_=case.run('corrupt-cell-cache',True)
        assert recovered==case.baseline and metrics['reused']==0 and metrics['invalid']==7 and metrics['generated']==7, metrics
        print('PASS corrupt checkpoints: all 7 entries rejected and exact baseline rebuilt',flush=True)
        warm,metrics,warm_file=case.run('repaired-warm-cache',True)
        assert warm==case.baseline and metrics['reused']==7 and metrics['generated']==0, metrics

        # These enter the processing callback before cache lookup and prove the
        # controls still work when all subsequent cells would otherwise reuse.
        paused,metrics,_=case.run('pause-resume-warm-cache',True,control='pauseCell')
        assert paused==case.baseline and metrics['reused']==7,metrics
        sentinel=previous_valid_output  # a real, different, fully generated ESP
        for mode in ('stopCell','stopPaused','stopSave'):
            case.run(mode+'-warm-cache',True,control=mode,sentinel=sentinel)
        print('PASS warm-cache Pause/Resume and Stop paths preserve exact output or previous file',flush=True)

        # Regenerate uses the same checkpoint results but still applies its
        # caller-specific output selection after placement restoration.
        cached_regen,metrics,_=case.run('regenerate-warm',True,regenerate=warm_file)
        uncached_regen,_,_=case.run('regenerate-fresh',False,regenerate=warm_file)
        assert cached_regen==uncached_regen and metrics['reused']==7,metrics
        print('PASS Regenerate: warm checkpoint output equals uncached Regenerate',flush=True)
        report['cases']=case.results
    report['status']='PASS'
    if args.report:
        args.report.parent.mkdir(parents=True,exist_ok=True)
        args.report.write_text(json.dumps(report,indent=2)+'\n',encoding='utf-8')
    print('Incremental generator smoke: 14 dependency changes, warm/cold equality, corruption, controls and Regenerate passed.',flush=True)


if __name__=='__main__':main()
