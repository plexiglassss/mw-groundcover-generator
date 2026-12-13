"""Reproducible full-Generator performance and exact-output benchmark.

Usage: python performance_benchmark.py BASELINE_SMOKE OPTIMIZED_SMOKE --report FILE
Optional --ini FILE --baseline-config-test EXE --optimized-config-test EXE
separately times real configuration parsing/validation. All world generation is
synthetic and must not be presented as a forecast for a full installed modlist.
"""
import argparse
import configparser
import hashlib
import io
import json
import math
import os
from pathlib import Path
import platform
import re
import shutil
import statistics
import struct
import subprocess
import tempfile
import time

import performance_equivalence as f

MAX_OUTPUT = 200 * 1024 * 1024


def sha(path):
    h=hashlib.sha256()
    with Path(path).open('rb') as source:
        for chunk in iter(lambda:source.read(1024*1024),b''):h.update(chunk)
    return h.hexdigest()


def records(data):
    cursor=0
    while cursor<len(data):
        assert cursor+16<=len(data),'truncated record'
        size=struct.unpack_from('<I',data,cursor+4)[0]
        end=cursor+16+size;assert end<=len(data),'truncated record payload'
        yield data[cursor:cursor+4],data[cursor+16:end],data[cursor:end]
        cursor=end
    assert cursor==len(data)


def census(data):
    result={'references':0,'statics':0,'cells':0}
    for tag,payload,_ in records(data):
        if tag==b'STAT':result['statics']+=1
        if tag!=b'CELL':continue
        result['cells']+=1;cursor=0
        while cursor<len(payload):
            assert cursor+8<=len(payload)
            kind=payload[cursor:cursor+4];size=struct.unpack_from('<I',payload,cursor+4)[0]
            cursor+=8;assert cursor+size<=len(payload)
            if kind==b'DATA' and size==24:result['references']+=1
            cursor+=size
    return result


def grid_nif(resolution=32,extent=230):
    """One real NiTriShape with 2,048 triangles, not thousands of tiny parts."""
    pack,ns=f.pack,f.static['ns']
    av=ns('')+pack('IIH',0xffffffff,0xffffffff,0)+pack('3f9ff3fII',0,0,0,1,0,0,0,1,0,0,0,1,1,0,0,0,0,0)
    verts=[]
    for y in range(resolution+1):
        for x in range(resolution+1):
            px=-extent+2*extent*x/resolution;py=-extent+2*extent*y/resolution
            verts.append((px,py,180+15*math.sin(px/extent*2)*math.cos(py/extent*3)))
    triangles=[]
    for y in range(resolution):
        for x in range(resolution):
            a=y*(resolution+1)+x;b=a+1;c=a+resolution+2;d=a+resolution+1
            triangles.extend(((a,b,c),(a,c,d)))
    assert len(verts)<65536 and len(triangles)<65536
    data=pack('HI',len(verts),1)+b''.join(pack('3f',*p) for p in verts)
    data+=pack('I4fIHIHI',0,0,0,0,1000,0,0,0,len(triangles),len(triangles)*3)
    data+=b''.join(pack('3H',*t) for t in triangles)+pack('H',0)
    node=ns('NiNode')+av+pack('III',1,1,0)
    shape=ns('NiTriShape')+av+pack('II',2,0xffffffff)
    return b'NetImmerse File Format, Version 4.0.0.2\n'+pack('II',0x04000002,3)+node+shape+ns('NiTriShapeData')+data+pack('II',1,0)


def configuration(kind):
    parser=configparser.ConfigParser(interpolation=None)
    parser.optionxform=str
    parser.read_string(f.config_text('many_zero_bans' if kind=='dense_zero_bans' else 'static_negative_edges'))
    parser['global']['bLawnmowerDeepClean']='1'
    for name in parser.sections():
        if name=='global':continue
        parser[name]['iGap']='40'
        if kind=='dense_zero_bans':
            # The supplied INI has 361 bans per populated exclusion list, and
            # every explicitly supplied iBanOff value is zero.
            for key in list(parser[name]):
                if re.fullmatch(r'(?:sBan|iBanOff)\d+',key):del parser[name][key]
            for i in range(361):
                parser[name]['sBan'+str(i)]='road.dds' if i==360 else 'unmatched_'+str(i)
                parser[name]['iBanOff'+str(i)]='0'
    buffer=io.StringIO();parser.write(buffer,space_around_delimiters=False)
    return buffer.getvalue()


def make_world(root,kind,side=3):
    root.mkdir(parents=True,exist_ok=True)
    base,patch,cfg,_=f.make_fixture(root,mixed=kind=='dense_zero_bans')
    definitions=b''.join(raw for tag,_,raw in records(base.read_bytes()) if tag not in (b'CELL',b'LAND'))
    # Keep the fixture's named records but replace its LAND/CELL topology.
    content=definitions
    coords=[(x-side//2,y-side//2) for x in range(side) for y in range(side)]
    for cx,cy in coords:
        x0,y0=cx*8192,cy*8192
        refs=b''
        if kind=='dense_zero_bans':
            placements=[(1024,2048,'ex_ai_boulder07'),(4096,2048,'ex_rock_mixed'),
                        (6144,6144,'ex_rock_detail'),(8180,4096,'ex_drystonewall_end_01'),
                        (6144,3072,'ex_common_house_test'),(1024,6144,'ex_generic_01'),
                        (4096,6144,'nograss_small')]
            for i,(x,y,identity) in enumerate(placements,1):refs+=f.ref(i,identity,x0+x,y0+y)
        else:
            for x in range(8):
                for y in range(8):
                    i=x*8+y+1
                    refs+=f.ref(i,'ex_rock_detail',x0+512+x*1024,y0+512+y*1024,0,(i%7)*0.17,0.8+(i%4)*0.12)
        content+=f.cell(cx,cy,refs,'Special Cell' if (cx,cy)==(0,0) else '', 'West Region' if cx<0 else 'East Region')
        content+=f.land(cx,cy,kind=='dense_zero_bans')
    base.write_bytes(content)
    patch.write_bytes(f.header('world.esm'))
    if kind=='complex_scenery':
        (root/'data/meshes/x/rock_detail.nif').write_bytes(grid_nif())
    ini=root/'generator.ini';ini.write_text(configuration(kind),encoding='utf-8')
    return {'root':root,'base':base,'patch':patch,'cfg':cfg,'ini':ini,'kind':kind,'source_cells':len(coords),
            'side':side,'dense_gap':40,'bans_per_profile':361 if kind=='dense_zero_bans' else 0,
            'rock_references_per_cell':64 if kind=='complex_scenery' else 3,
            'detailed_rock_triangles':2048 if kind=='complex_scenery' else 512}


def run(exe,world,variant,iteration,cache_mode='disabled',workers=1):
    root=world['root'];output=root/f'{variant}-{iteration}.esp';log=root/f'{variant}-{iteration}.log'
    env=dict(os.environ)
    for key in ('MWGC_TEST_WRITE_CONTROL','MWGC_TEST_SEED','MWGC_TEST_REGENERATE','MWGC_TEST_LOG'):
        env.pop(key,None)
    env.update(MWGC_WORKERS=str(workers),MWGC_TEST_SEED='42',
               MWGC_DISABLE_MODEL_CACHE='1' if cache_mode=='disabled' else '0',
               MWGC_DISABLE_CELL_CACHE='1' if cache_mode=='disabled' else '0',
               MWGC_MODEL_CACHE_DIR=str(root/'model-cache'),MWGC_CELL_CACHE_DIR=str(root/'cell-cache'))
    if cache_mode!='disabled':env['MWGC_TEST_LOG']=str(log)
    start=time.perf_counter()
    completed=subprocess.run([str(exe),str(world['ini']),str(world['base']),str(output),str(world['cfg']),str(world['patch'])],
                             env=env,capture_output=True,text=True,timeout=180)
    seconds=time.perf_counter()-start
    assert completed.returncode==0,f'{variant}: {completed.stdout}\n{completed.stderr}'
    assert output.stat().st_size<=MAX_OUTPUT,f'{variant}: output exceeds bounded benchmark size'
    data=output.read_bytes()
    result={'variant':variant,'iteration':iteration,'seconds':seconds,'bytes':len(data),
            'sha256':hashlib.sha256(data).hexdigest(),'workers_requested':workers,'cache_mode':cache_mode,
            'file_logging':cache_mode!='disabled',**census(data)}
    assert result['references']>10000 and result['statics']>=2,'benchmark fixture produced too little output'
    if cache_mode!='disabled':
        text=log.read_text(encoding='utf-8')
        counts=re.search(r'Incremental generation: (\d+) reused source cells, (\d+) generated; (\d+) misses, (\d+) invalid entries, (\d+) decoded payload failures, (\d+) stored',text)
        assert counts,'cached benchmark did not report checkpoint results'
        result.update(dict(zip(('reused','generated','misses','invalid','decode_failures','stored'),map(int,counts.groups()))))
        model=re.search(r'Solid clearance model summary: .*?; (\d+) parsed, (\d+) persistent cache hits',text)
        if model:result['models_parsed'],result['model_cache_hits']=map(int,model.groups())
    print(f'{world["kind"]} {variant} #{iteration}: {seconds:.3f}s, {result["references"]:,} refs, {len(data):,} bytes',flush=True)
    output.unlink() # retain bounded fixture inputs/caches, not every repeated ESP
    return data,result


def summarize(runs):
    groups={}
    for row in runs:groups.setdefault(row['variant'],[]).append(row['seconds'])
    median={name:statistics.median(samples) for name,samples in groups.items()}
    baseline=median['baseline'];single=median['optimized_1'];eight=median['optimized_8']
    return {'median_seconds':median,'speedup_vs_baseline':{name:baseline/value for name,value in median.items()},
            'eight_workers_vs_one':single/eight,'note':'Process wall time includes generation, parsing and output write; equality checking and census occur outside the timed interval.'}


def host_metadata():
    result={'platform':platform.platform(),'python':platform.python_version(),'logical_cpus_reported':os.cpu_count()}
    try:result['affinity_cpu_count']=len(os.sched_getaffinity(0))
    except (AttributeError,OSError):result['affinity_cpu_count']=None
    result['cgroup']={}
    for p in ('/sys/fs/cgroup/cpu.max','/sys/fs/cgroup/cpu/cpu.cfs_quota_us','/sys/fs/cgroup/cpu/cpu.cfs_period_us','/sys/fs/cgroup/memory.max'):
        try:result['cgroup'][p]=Path(p).read_text().strip()
        except OSError:result['cgroup'][p]='unavailable'
    result['cpu_quota_known']=any(value!='unavailable' for key,value in result['cgroup'].items() if 'cpu' in key)
    return result


def profile_ini(path):
    data=path.read_bytes();section='';bans={};gaps=[];distances={}
    for line in data.decode('utf-8-sig').splitlines():
        line=line.strip()
        if line.startswith('[') and line.endswith(']'):section=line[1:-1];bans.setdefault(section,0)
        if re.match(r'sBan\d+\s*=',line):bans[section]+=1
        if re.match(r'iGap\s*=\s*40\s*$',line):gaps.append(section)
        m=re.match(r'iBanOff\d+\s*=\s*(-?\d+)\s*$',line)
        if m:distances[m[1]]=distances.get(m[1],0)+1
    values=[n for n in bans.values() if n]
    return {'sha256':hashlib.sha256(data).hexdigest(),'bytes':len(data),'sections':len(bans),
            'gap40_profiles':len(gaps),'profiles_with_bans':len(values),
            'median_bans':statistics.median(values),'maximum_bans':max(values),'explicit_ban_distances':distances}


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('baseline',type=Path);parser.add_argument('optimized',type=Path)
    parser.add_argument('--report',type=Path,required=True)
    parser.add_argument('--case',choices=('dense_zero_bans','complex_scenery'),action='append')
    parser.add_argument('--ini',type=Path);parser.add_argument('--baseline-config-test',type=Path);parser.add_argument('--optimized-config-test',type=Path)
    args=parser.parse_args()
    report={'scope':'Synthetic full-generator cases with unchanged input and complete byte equality; no full-modlist runtime prediction',
            'host':host_metadata(),'sources':{},'executables':{},'cases':[]}
    for name in ('performance_benchmark.py','performance_equivalence.py','static_footprint_smoke.py','architecture_generator_smoke.py'):
        report['sources'][name]=sha(Path(__file__).with_name(name))
    with tempfile.TemporaryDirectory(prefix='mwgc-benchmark-') as tmp:
        root=Path(tmp);binaries=root/'bin';binaries.mkdir()
        frozen=[]
        for label,path in (('baseline',args.baseline),('optimized',args.optimized)):
            target=binaries/(label+path.suffix);shutil.copy2(path,target);frozen.append(target)
            report['executables'][label]={'source':str(path.resolve()),'sha256':sha(target),'bytes':target.stat().st_size}
        baseline,optimized=frozen
        for kind in args.case or ('dense_zero_bans','complex_scenery'):
            world=make_world(root/kind,kind,3)
            reference,first=run(baseline,world,'baseline',1)
            # Avoid publishing subsecond startup noise as a substantial workload.
            calibration=None
            if first['seconds']<1.0:
                calibration=first;shutil.rmtree(world['root']);world=make_world(root/kind,kind,5)
                reference,first=run(baseline,world,'baseline',1)
            repeats=3 if first['seconds']<8 else 2 if first['seconds']<22 else 1
            case={'fixture':{k:v for k,v in world.items() if not isinstance(v,Path)},'runs':[first],
                  'fixture_files':{str(p.relative_to(world['root'])):sha(p) for p in world['root'].rglob('*') if p.is_file()},
                  'repetitions':repeats,'calibration':calibration}
            for iteration in range(2,repeats+1):
                data,row=run(baseline,world,'baseline',iteration);assert data==reference,'baseline nondeterministic';case['runs'].append(row)
            for variant,workers in (('optimized_1',1),('optimized_8',8)):
                for iteration in range(1,repeats+1):
                    data,row=run(optimized,world,variant,iteration,workers=workers)
                    assert data==reference,f'{kind} {variant}: complete ESP differs from baseline';row['complete_bytes_equal']=True;case['runs'].append(row)
            for iteration in range(1,repeats+1):
                for folder in ('model-cache','cell-cache'):
                    shutil.rmtree(world['root']/folder,ignore_errors=True)
                data,row=run(optimized,world,'optimized_cold',iteration,cache_mode='cold',workers=8)
                assert data==reference,f'{kind}: cold cache output differs'
                assert row['reused']==0 and row['generated']==world['source_cells'],row
                row['complete_bytes_equal']=True;case['runs'].append(row)
                data,row=run(optimized,world,'optimized_warm',iteration,cache_mode='warm',workers=8)
                assert data==reference,f'{kind}: warm cache output differs'
                assert row['reused']==world['source_cells'] and row['generated']==0,row
                row['complete_bytes_equal']=True;case['runs'].append(row)
            case['summary']=summarize(case['runs']);report['cases'].append(case)
            print(kind+' medians: '+json.dumps(case['summary']),flush=True)
            args.report.parent.mkdir(parents=True,exist_ok=True);args.report.write_text(json.dumps(report,indent=2)+'\n')
        if args.ini:
            report['real_ini']=profile_ini(args.ini)
            report['real_ini']['runs']=[]
            for label,executable in (('baseline',args.baseline_config_test),('optimized',args.optimized_config_test)):
                if not executable:continue
                target=binaries/(label+'-config'+executable.suffix);shutil.copy2(executable,target)
                report['real_ini'][label+'_executable_sha256']=sha(target)
                for iteration in range(1,4):
                    start=time.perf_counter();p=subprocess.run([str(target),str(args.ini.resolve())],capture_output=True,text=True,timeout=180);elapsed=time.perf_counter()-start
                    assert p.returncode==0,p.stdout+'\n'+p.stderr
                    report['real_ini']['runs'].append({'variant':label,'iteration':iteration,'seconds':elapsed,'output':p.stdout.strip()})
                    print(f'Actual unchanged INI {label} parse+20 checks #{iteration}: {elapsed:.3f}s',flush=True)
    report['status']='PASS'
    args.report.write_text(json.dumps(report,indent=2)+'\n')
    print('Performance benchmark PASS: all compared ESP bytes identical; warm reuse confirmed by generator logs.',flush=True)


if __name__=='__main__':main()
