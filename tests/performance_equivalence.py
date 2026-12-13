"""Compare complete 0.6.15 and optimized Generator ESP bytes on shared fixtures.

Usage: python performance_equivalence.py BASELINE_SMOKE OPTIMIZED_SMOKE
Optional --report FILE records timings, byte hashes and independently read
reference counts. These are synthetic workloads, not full-modlist forecasts.
"""
import argparse
import ast
import hashlib
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import time


def fixture_functions(filename):
    """Reuse only pure fixture definitions; never execute old test scenarios."""
    tree = ast.parse(Path(__file__).with_name(filename).read_text())
    selected = [node for node in tree.body if isinstance(node, (ast.Import, ast.ImportFrom, ast.FunctionDef))]
    namespace = {}
    exec(compile(ast.Module(body=selected, type_ignores=[]), filename, 'exec'), namespace)
    return namespace


static = fixture_functions('static_footprint_smoke.py')
architecture = fixture_functions('architecture_generator_smoke.py')
pack, sub, rec, st, ref = [static[k] for k in ('pack', 'sub', 'rec', 'st', 'ref')]


def header(*masters):
    return rec('TES3', sub('HEDR', pack('fI', 1.3, 0) + bytes(288) + pack('I', 100))
               + b''.join(sub('MAST', st(m)) + sub('DATA', pack('Q', 0)) for m in masters))


def cell(cx, cy, refs=b'', name='', region=None):
    return rec('CELL', sub('NAME', st(name)) + sub('DATA', pack('iii', 0, cx, cy))
               + (sub('RGNN', st(region)) if region is not None else b'') + refs)


def land(cx, cy, mixed=False, raised=False):
    heights = bytearray(65 * 65)
    if raised:
        for y in range(65):
            for x in range(65):
                heights[y * 65 + x] = (1 if (x + y) % 7 == 0 else -1 if (x + y) % 11 == 0 else 0) & 255
    textures = []
    # Actual VTEX 4x4 block storage, not a row-major approximation.
    for by in range(4):
        for bx in range(4):
            for yy in range(4):
                for xx in range(4):
                    x, y = bx * 4 + xx, by * 4 + yy
                    textures.append(1 + ((x // 4 + y // 4 + cx - cy) % 3) if mixed else 1)
    return rec('LAND', sub('INTV', pack('ii', cx, cy))
               + sub('VHGT', pack('f', (cx - cy) * 9 if raised else 0) + heights + bytes(3))
               + sub('VTEX', pack('256H', *textures)))


def ltex(index, identity, texture):
    return rec('LTEX', sub('NAME', st(identity)) + sub('INTV', pack('I', index)) + sub('DATA', st(texture)))


def read_references(data):
    refs = []
    offset = 0
    statics = 0
    while offset < len(data):
        assert offset + 16 <= len(data), 'truncated record header'
        kind, length = data[offset:offset+4], struct.unpack_from('<I', data, offset + 4)[0]
        end = offset + 16 + length
        assert end <= len(data), 'truncated record payload'
        if kind == b'STAT':
            statics += 1
        if kind == b'CELL':
            cursor = offset + 16
            while cursor < end:
                assert cursor + 8 <= end, 'truncated subrecord header'
                tag, size = data[cursor:cursor+4], struct.unpack_from('<I', data, cursor + 4)[0]
                payload = data[cursor+8:cursor+8+size]
                assert len(payload) == size and cursor + 8 + size <= end
                if tag == b'DATA' and size == 24:
                    refs.append(struct.unpack('<6f', payload))
                cursor += 8 + size
            assert cursor == end
        offset = end
    assert offset == len(data)
    return refs, statics


def common_profile(gap=64):
    return {'bPlaceGrass': 1, 'iGap': gap, 'sChance0': 60, 'sMesh0': 'x/grass.nif',
            'sChance1': 25, 'sMesh1': 'x/flower.nif', 'sChance2': 15, 'sId2': 'existing_grass',
            'fMinHeight': -2000, 'fMaxHeight': 2000, 'fMaximumAngle': 180,
            'fPosMin': -15, 'fPosMax': 15, 'fSclMin': 0.4, 'fSclMax': 2.3,
            'bAlignObjectNormalToGround': 1}


def config_text(label):
    global_options = {'bLawnmower': 1, 'bLawnmowerMeshClearance': 1, 'bLawnmowerDeepClean': 1,
                      'bLawnmowerArchitectureClearance': 1, 'bLawnmowerPatches': 1,
                      'bLawnmowerStaticFootprint': 1, 'fLawnmowerStaticFootprintPadding': 12,
                      'fLawnmowerGeneratedFootprint': 10, 'fLawnmowerPatchFootprint': 14,
                      'iZPositionModifier': 0}
    a, b, road = common_profile(), common_profile(80), common_profile(128)
    b.update({'bRandClump': 1, 'fSolidClearance': 8})
    road.update({'fSparseTileChance': 0.35})
    if label == 'static_negative_edges':
        global_options['bLawnmowerDeepClean'] = 0  # footprint mode must still cross cells
    elif label in ('clumps_blending_patches', 'many_zero_bans', 'mixed_distance_bans'):
        a.update({'bRandClump': 1, 'bBlendNeighborTextures': 1, 'fBlendNeighborRadius': 160,
                  'fBlendNeighborChanceMax': 0.8, 'fTextureEdgeFadeDistance': 70,
                  'fTextureEdgeFadeMinChance': 0.3})
        b.update({'bBlendNeighborTextures': 1, 'fBlendNeighborRadius': 180, 'fBlendNeighborChanceMax': 0.7})
        a.update({'bPatch0': 1, 'sPatchName0': 'noisy flowers', 'iPatchCellSize0': 768,
                  'iPatchGap0': 80, 'fPatchChance0': 0.85, 'fPatchRadiusMin0': 250,
                  'fPatchRadiusMax0': 520, 'fPatchNoise0': 0.38, 'bPatchSuppressBase0': 1,
                  'sPatchChance0_0': 75, 'sPatchMesh0_0': 'x/flower.nif',
                  'sPatchChance0_1': 25, 'sPatchMesh0_1': 'x/grass.nif',
                  'fPatchPosMin0': -22, 'fPatchPosMax0': 22, 'fPatchSolidClearance0': 6,
                  'bPatch1': 1, 'sPatchName1': 'sparse clusters', 'iPatchCellSize1': 512,
                  'iPatchGap1': 530, 'fPatchChance1': 0.65, 'fPatchRadiusMin1': 150,
                  'fPatchRadiusMax1': 650, 'fPatchNoise1': 0.5, 'bPatchSuppressBase1': 0,
                  'sPatchChance1_0': 100, 'sPatchMesh1_0': 'x/flower.nif'})
    if label == 'many_zero_bans':
        for profile in (a, b):
            for i in range(160):
                profile['sBan' + str(i)] = 'unmatched_texture_' + str(i)
                profile['iBanOff' + str(i)] = 0
            profile.update({'sBan160': 'road.dds', 'iBanOff160': 0})
    if label == 'mixed_distance_bans':
        a.update({'sBan0': 'road.dds', 'iBanOff0': 96, 'sBan1': 'unused', 'iBanOff1': 0,
                  'sBan2': 'different_missing', 'iBanOff2': -32})
        b.update({'sBan0': 'road', 'iBanOff0': 0, 'sBan1': 'grass_a.dds', 'iBanOff1': 55})
    if label == 'terrain_sparse_thresholds':
        a.update({'iGap': 530, 'fSparseTileChance': 0.72, 'fMaximumAngle': 17,
                  'fMinimumAngle': 1, 'fMinHeight': -120, 'fMaxHeight': 200})
        b.update({'iGap': 630, 'fMaximumAngle': 26, 'fSclMin': 1, 'fSclMax': 1})
        road.update({'iGap': 700, 'fSparseTileChance': 1, 'fMaximumAngle': 80})
    profiles = {'global': global_options, 'grass_a': a, 'grass_b': b, 'road': road}
    # Path priority and the named/region selectors are exercised independently
    # of raw texture-ID matching. These profiles intentionally differ in gap.
    if label != 'static_negative_edges':
        profiles['grass_a.dds:Special Cell'] = dict(a, iGap=72)
        profiles['grass_b:ANY_NAMED_CELL'] = dict(b, iGap=88)
        profiles['grass_a:West Region'] = dict(a, iGap=96)
    return ''.join('[' + name + ']\n' + ''.join(str(k)+'='+str(v)+'\n' for k, v in values.items())
                   for name, values in profiles.items())


def make_fixture(root, mixed=False, raised=False):
    meshes = root / 'data' / 'meshes' / 'x'
    meshes.mkdir(parents=True)
    rectangle = [(-160, -60, 180), (160, -60, 180), (160, 60, 180), (-160, 60, 180)]
    small_collision = [(-24, 0, -30), (24, 0, -30), (24, 0, 30), (-24, 0, 30)]
    diamond = [(-110, 0, 150), (0, -110, 150), (110, 0, 150), (0, 110, 150)]
    grass = [(-5, 0, 0), (5, 0, 0), (5, 0, 30), (-5, 0, 30)]
    (meshes / 'rock_mixed.nif').write_bytes(static['nif'](rectangle, small_collision))
    (meshes / 'boulder.nif').write_bytes(static['nif'](diamond))
    (meshes / 'grass.nif').write_bytes(static['nif'](grass))
    (meshes / 'flower.nif').write_bytes(architecture['nif']([(-20, 0, 0), (20, 0, 0), (20, 0, 75), (-20, 0, 75)]))
    # 512 triangles in a projected rock top exercise the exact mesh BVH.
    quads = []
    for x in range(16):
        for y in range(16):
            x0, y0 = -160 + 20*x, -160 + 20*y
            quads.append([(x0, y0, 180), (x0+20, y0, 180), (x0+20, y0+20, 180), (x0, y0+20, 180)])
    (meshes / 'rock_detail.nif').write_bytes(architecture['nif'](*quads))
    (meshes / 'wall.nif').write_bytes(architecture['nif']([(-360, 0, -50), (360, 0, -50), (360, 0, 150), (-360, 0, 150)]))
    (meshes / 'house.nif').write_bytes(architecture['nif'](
        [(-96,-96,180),(96,-96,180),(96,96,180),(-96,96,180)],
        [(-96,-96,-30),(-96,96,-30),(-96,96,180),(-96,-96,180)]))
    (meshes / 'generic.nif').write_bytes(architecture['nif']([(-120,0,-30),(120,0,-30),(120,0,120),(-120,0,120)], explicit=True))
    cfg = root / 'openmw.cfg'
    cfg.write_text('data="'+str(root/'data')+'"\n', encoding='utf-8')
    definitions = [('ex_ai_boulder07', 'boulder'), ('ex_rock_mixed', 'rock_mixed'), ('ex_rock_detail', 'rock_detail'),
                   ('ex_drystonewall_end_01', 'wall'), ('ex_common_house_test', 'house'), ('ex_generic_01', 'generic'),
                   ('ex_rock_missing', 'missing'), ('nograss_small', 'missing'), ('existing_grass', 'grass')]
    content = header() + ltex(0,'grass_a','grass_a.dds') + ltex(1,'grass_b','grass_b.dds') + ltex(2,'road','road.dds')
    content += b''.join(static['obj'](identity, 'x/'+model+'.nif') for identity, model in definitions)
    coordinates = [(-1,-1),(-1,0),(0,-1),(0,0),(1,0)]
    projected = []
    for cx, cy in coordinates:
        x, y = cx*8192, cy*8192
        refs = ref(1,'ex_ai_boulder07',x+2048,y+2048)
        refs += ref(2,'ex_rock_mixed',x+4096,y+2048)
        refs += ref(3,'ex_rock_detail',x+6144,y+6144)
        refs += ref(4,'ex_drystonewall_end_01',x+8180,y+4096)
        refs += ref(5,'ex_common_house_test',x+6144,y+3072)
        refs += ref(6,'ex_generic_01',x+1024,y+6144)
        refs += ref(7,'ex_rock_missing',x+2048,y+6144)
        refs += ref(8,'nograss_small',x+4096,y+6144)
        # A rotated and scaled overhang crosses each positive/negative CELL edge.
        refs += ref(9,'ex_rock_mixed',x+8176,y+2048,0,math.pi/2,1.5)
        name = 'Special Cell' if (cx,cy)==(0,0) else ('Named Other' if (cx,cy)==(1,0) else '')
        region = 'West Region' if cx<0 else 'East Region'
        content += cell(cx,cy,refs,name,region) + land(cx,cy,mixed,raised)
        projected.extend([('diamond',x+2048,y+2048,110,110),('box',x+4096,y+2048,160,60),
                          ('box',x+6144,y+6144,160,160),('box',x+8176,y+2048,90,240)])
    base = root / 'world.esm'; base.write_bytes(content)
    # Metadata-only override must retain LAND ownership and independent
    # name/region fallbacks. Includes moved/deleted object resolution.
    override = root / 'patch.esp'
    override.write_bytes(header('world.esm') + cell(-1,0,b'', '', 'West Region')
        + cell(0,0, sub('FRMR',pack('I',0x01000007))+sub('DELE',pack('I',0)), '', None))
    return base, override, cfg, projected


def ensure_no_roots_under_rocks(refs, shapes):
    for x,y,*_ in refs:
        for kind,cx,cy,rx,ry in shapes:
            inside = abs(x-cx)+abs(y-cy) < rx-0.01 if kind=='diamond' else abs(x-cx)<rx-0.01 and abs(y-cy)<ry-0.01
            assert not inside, f'root ({x},{y}) underneath {kind} at ({cx},{cy})'


def execute(exe, ini, inputs, output, cfg, workers, seed=None):
    env = dict(os.environ)
    for key in ('MWGC_TEST_WRITE_CONTROL','MWGC_TEST_SEED','MWGC_TEST_REGENERATE','MWGC_TEST_LOG'):
        env.pop(key, None)
    env.update(MWGC_WORKERS=str(workers), MWGC_DISABLE_MODEL_CACHE='1', MWGC_DISABLE_CELL_CACHE='1',
               MWGC_MODEL_CACHE_DIR=str(output.parent/'unused-model-cache'), MWGC_CELL_CACHE_DIR=str(output.parent/'unused-cell-cache'))
    if seed is not None:
        env['MWGC_TEST_SEED'] = str(seed)
    start = time.perf_counter()
    result = subprocess.run([str(exe),str(ini),str(inputs[0]),str(output),str(cfg),*[str(p) for p in inputs[1:]]],
                            env=env, capture_output=True, text=True, timeout=240)
    elapsed = time.perf_counter()-start
    assert result.returncode==0, f'{exe} failed for {ini.name}:\n{result.stdout}\n{result.stderr}'
    data = output.read_bytes()
    refs, statics = read_references(data)
    assert refs and statics, 'fixture produced no meaningful output'
    return data, refs, {'seconds':elapsed,'bytes':len(data),'references':len(refs),'statics':statics,
                        'sha256':hashlib.sha256(data).hexdigest(),'workers':workers,'seed':42 if seed is None else seed}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('baseline',type=Path)
    parser.add_argument('optimized',type=Path)
    parser.add_argument('--report',type=Path)
    args = parser.parse_args()
    report={'scope':'Synthetic complete-output comparisons; timings are not a full-modlist prediction', 'cases':[]}
    labels=('static_negative_edges','clumps_blending_patches','many_zero_bans','mixed_distance_bans','terrain_sparse_thresholds')
    with tempfile.TemporaryDirectory(prefix='mwgc-equivalence-') as directory:
        for label in labels:
            root=Path(directory)/label; root.mkdir()
            inputs=make_fixture(root,mixed=label!='static_negative_edges',raised=label=='terrain_sparse_thresholds')
            base,patch,cfg,shapes=inputs
            ini=root/'generator.ini';ini.write_text(config_text(label),encoding='utf-8')
            reference,refs,before=execute(args.baseline,ini,[base,patch],root/'baseline.esp',cfg,1)
            if label=='static_negative_edges': ensure_no_roots_under_rocks(refs,shapes)
            case={'name':label,'baseline':before,'optimized':[]}
            for workers in (1,4,8):
                data,refs,metrics=execute(args.optimized,ini,[base,patch],root/f'optimized-{workers}.esp',cfg,workers)
                if data != reference:
                    first=next((i for i,(a,b) in enumerate(zip(data,reference)) if a!=b),min(len(data),len(reference)))
                    raise AssertionError(f'{label}, {workers} workers: full ESP differs at byte {first}; old {len(reference)} bytes, new {len(data)} bytes')
                if label=='static_negative_edges': ensure_no_roots_under_rocks(refs,shapes)
                metrics['complete_bytes_equal']=True;case['optimized'].append(metrics)
                print(f'PASS {label}, {workers} workers: all {len(data)} bytes identical; {len(refs)} references; old={before["seconds"]:.3f}s new={metrics["seconds"]:.3f}s',flush=True)
            if label=='static_negative_edges':
                seeded,_,one=execute(args.optimized,ini,[base,patch],root/'seeded-1.esp',cfg,1,1234567)
                seeded8,_,eight=execute(args.optimized,ini,[base,patch],root/'seeded-8.esp',cfg,8,1234567)
                assert seeded == seeded8, 'alternate seed changed with worker count'
                assert seeded != reference, 'alternate seed override was ignored'
                case['alternate_seed']={'one_worker':one,'eight_workers':eight,'complete_bytes_equal':True}
                print('PASS alternate seed 1234567: worker-count deterministic and different from seed42',flush=True)
            report['cases'].append(case)
    report['status']='PASS'
    if args.report:
        args.report.parent.mkdir(parents=True,exist_ok=True)
        args.report.write_text(json.dumps(report,indent=2)+'\n',encoding='utf-8')
    print('Performance equivalence: 15 baseline comparisons and one alternate-seed comparison passed.')


if __name__=='__main__':main()
