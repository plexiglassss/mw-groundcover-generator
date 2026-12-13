"""Run the compiled test set and end-to-end synthetic fixtures (Windows/POSIX)."""
from pathlib import Path
import argparse, json, os, subprocess, sys, time
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('bin',type=Path);p.add_argument('--baseline',type=Path);p.add_argument('--output',type=Path,default=Path('test-results'))
a=p.parse_args();a.output.mkdir(parents=True,exist_ok=True)
suffix='.exe' if os.name=='nt' else ''
def exe(name):return str((a.bin/(name+suffix)).resolve())
commands=[]
for name in ['UnicodePath','Architecture','Coverage','WriteControl','LayoutSeed','GeometryAcceleration','TerrainLookup','SolidAssetCache','GenerationCache','GenerationSnapshot','ParallelWork','WorldInputs','PlacementModels','EspReader','BlockerBaseCache']:
 commands.append((name,[exe('MWGroundcover'+name+'Test')]))
script=Path(__file__).resolve().parent;smoke=exe('MWGroundcoverArchitectureSmoke')
for name in ['architecture_generator_smoke','coverage_generator_smoke','static_footprint_smoke']:
 commands.append((name,[sys.executable,str(script/(name+'.py')),smoke]))
commands.append(('incremental_generator_smoke',[sys.executable,str(script/'incremental_generator_smoke.py'),smoke,'--report',str((a.output/'incremental.json').resolve())]))
if a.baseline:
 commands.append(('startup_input_smoke',[sys.executable,str(script/'startup_input_smoke.py'),str(a.baseline.resolve()),smoke,'--report',str((a.output/'startup-input.json').resolve())]))
 commands.append(('performance_equivalence',[sys.executable,str(script/'performance_equivalence.py'),str(a.baseline.resolve()),smoke,'--report',str((a.output/'equivalence.json').resolve())]))
 commands.append(('clearance_bucket_regression',[sys.executable,str(script/'clearance_bucket_regression.py'),str(a.baseline.resolve()),smoke]))
 commands.append(('clearance_bucket_epsilon_regression',[sys.executable,str(script/'clearance_bucket_epsilon_regression.py'),str(a.baseline.resolve()),smoke,'--report',str((a.output/'clearance-epsilon.json').resolve())]))
results=[]
for name,argv in commands:
 start=time.perf_counter();env=dict(os.environ);env['MWGC_DISABLE_MODEL_CACHE']='1';env['MWGC_DISABLE_CELL_CACHE']='1'
 try:
  result=subprocess.run(argv,env=env,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,timeout=300)
 except subprocess.TimeoutExpired as error:
  captured=error.stdout or ''
  if isinstance(captured,bytes):captured=captured.decode('utf-8',errors='replace')
  result=subprocess.CompletedProcess(argv,124,captured+'\nFAIL: test exceeded its 300-second limit.\n')
 except OSError as error:
  result=subprocess.CompletedProcess(argv,127,'FAIL: could not execute test: '+str(error)+'\n')
 elapsed=time.perf_counter()-start;(a.output/(name+'.log')).write_text(result.stdout,encoding='utf-8')
 results.append({'name':name,'argv':argv,'seconds':elapsed,'exit_code':result.returncode})
 print(('PASS' if result.returncode==0 else 'FAIL'),name,f'{elapsed:.3f}s',flush=True)
 (a.output/'runs.json').write_text(json.dumps(results,indent=2)+'\n',encoding='utf-8')
 if result.returncode:print(result.stdout,flush=True)
sys.exit(1 if any(row['exit_code'] for row in results) else 0)
