import struct as s, pathlib as p, subprocess, sys, tempfile, atexit, shutil
P=p.Path
root=P(tempfile.mkdtemp(prefix='grass_fixture_')); atexit.register(shutil.rmtree, root, ignore_errors=True); (root/'data/meshes/x').mkdir(parents=True)
def pack(fmt,*v):return s.pack('<'+fmt,*v)
def sub(t,d):return t.encode()+pack('I',len(d))+d
def rec(t,d):return t.encode()+pack('III',len(d),0,0)+d
def st(x):return x.encode()+b'\0'
def nstr(x):return pack('I',len(x))+x.encode()
def nif(*quads, explicit=False):
 av=nstr('')+pack('IIH',0xffffffff,0xffffffff,0)+pack('3f9ff3fII',0,0,0,1,0,0,0,1,0,0,0,1,1,0,0,0,0,0)
 result=b'NetImmerse File Format, Version 4.0.0.2\n'+pack('II',0x04000002,1+2*len(quads))+nstr('RootCollisionNode' if explicit else 'NiNode')+av+pack('I',len(quads))+b''.join(pack('I',1+2*i) for i in range(len(quads)))+pack('I',0)
 for i,vertices in enumerate(quads):
  geom=pack('HI',4,1)+b''.join(pack('3f',*v) for v in vertices)+pack('I4fIHIHI',0,0,0,0,1000,0,0,0,2,6)+pack('6HH',0,1,2,0,2,3,0)
  result+=nstr('NiTriShape')+av+pack('II',2+2*i,0xffffffff)+nstr('NiTriShapeData')+geom
 return result+pack('II',1,0)
(root/'data/meshes/x/wall.nif').write_bytes(nif([(-300,0,-30),(300,0,-30),(300,0,100),(-300,0,100)]))
(root/'data/meshes/x/grass.nif').write_bytes(nif([(-5,0,0),(5,0,0),(5,0,30),(-5,0,30)]))
(root/'data/meshes/x/door.nif').write_bytes(nif([(-30,0,-30),(30,0,-30),(30,0,100),(-30,0,100)]))
(root/'data/meshes/x/house.nif').write_bytes(nif([(-96,-96,100),(96,-96,100),(96,96,100),(-96,96,100)],[(-96,-96,-30),(-96,96,-30),(-96,96,100),(-96,-96,100)]))
(root/'data/meshes/x/generic.nif').write_bytes(nif([(-300,0,-30),(300,0,-30),(300,0,100),(-300,0,100)],explicit=True))
(root/'data/meshes/x/genericvisual.nif').write_bytes(nif([(-300,0,-30),(300,0,-30),(300,0,100),(-300,0,100)]))
(root/'openmw.cfg').write_text(f'data="{root}/data"\n')
# Cell 0,0 and 1,0; wall near border, door elsewhere, no-grass marker and unresolved wall.
def ref(i,id,x,y,z=16,rz=0):return sub('FRMR',pack('I',i))+sub('NAME',st(id))+sub('DATA',pack('6f',x,y,z,0,0,rz))
def cell(cx,cy,refs):return rec('CELL',sub('NAME',st(''))+sub('DATA',pack('iii',0,cx,cy))+refs)
def land(cx,cy):return rec('LAND',sub('INTV',pack('ii',cx,cy))+sub('VHGT',pack('f',0)+bytes(65*65))+sub('VTEX',pack('256H',*([1]*256))))
def obj(type,id,path):return rec(type,sub('NAME',st(id))+sub('MODL',st(path)))
fixture=rec('TES3',sub('HEDR',pack('fI',1.3,0)+bytes(288)+pack('I',10)))+rec('LTEX',sub('NAME',st('grass_tex'))+sub('INTV',pack('I',0))+sub('DATA',st('grass.dds')))+obj('STAT','ex_drystonewall_end_01','x/wall.nif')+obj('DOOR','ex_test_door','x/door.nif')+obj('STAT','ex_missing_wall','x/missing.nif')+obj('STAT','ex_common_house_test','x/house.nif')+obj('STAT','nograss_small','x/marker.nif')+obj('STAT','ex_generic_01','x/generic.nif')+obj('STAT','ex_generic_02','x/genericvisual.nif')+cell(0,0,ref(1,'ex_drystonewall_end_01',8000,4096)+ref(2,'ex_test_door',2048,4096)+ref(3,'ex_missing_wall',4096,4096)+ref(4,'nograss_small',1024,2048)+ref(5,'ex_common_house_test',6144,4096)+ref(6,'ex_generic_01',2048,6144)+ref(7,'ex_generic_02',4096,6144))+cell(1,0,b'')+land(0,0)+land(1,0)
(root/'fixture.esp').write_bytes(fixture)
base='''[global]\nbLawnmower=1\nbLawnmowerMeshClearance=1\nbLawnmowerDeepClean=1\nbLawnmowerPatches=1\niZPositionModifier=0\nfLawnmowerGeneratedFootprint=10\n[grass_tex]\nbPlaceGrass=1\niGap=32\nsChance0=100\nsMesh0=x/grass.nif\nfMinHeight=-100\nfMaxHeight=1000\nfMaximumAngle=180\nfPosMin=0\nfPosMax=0\nfSclMin=1\nfSclMax=1\n'''
def readpos(path):
 b=path.read_bytes(); off=0; out=set()
 while off<len(b):
  t=b[off:off+4]; n=s.unpack_from('<I',b,off+4)[0]; d=b[off+16:off+16+n]; off+=16+n
  if t!=b'CELL':continue
  j=0
  while j<len(d):
   typ=d[j:j+4]; ln=s.unpack_from('<I',d,j+4)[0]; dat=d[j+8:j+8+ln];j+=8+ln
   if typ==b'DATA' and ln==24:out.add(tuple(round(v,2) for v in s.unpack('<6f',dat)[:2]))
 return out
out=[]
for mode in (0,1):
 ini=root/f'config{mode}.ini'; ini.write_text(base.replace('[global]','[global]\nbLawnmowerArchitectureClearance='+str(mode)+'\nfLawnmowerArchitecturePatchPadding=0'))
 target=root/f'out{mode}.esp'; subprocess.run([sys.argv[1],str(ini),str(root/'fixture.esp'),str(target),str(root/'openmw.cfg')],check=True);out.append(readpos(target))
old,new=out
checks=[('new positions restored close to wall',(8000,4128) not in old and (8000,4128) in new),('wall root excluded',(8000,4096) not in new),('wall across cell boundary excluded',(8224,4096) not in new),('grass beside wall across cell boundary restored',(8224,4128) in new),('door root excluded',(2048,4096) not in new),('door halo restored',(2048,4160) not in old and (2048,4160) in new),('unresolved geometry keeps legacy radius',(4160,4096) not in old and (4160,4096) not in new),('no grass marker unchanged',(1056,2048) not in old and (1056,2048) not in new),('house footprint excluded',(6144,4096) not in new),('grass near house restored',(6272,4096) not in old and (6272,4096) in new),('generic explicit model still blocks root',(2048,6144) not in new),('generic explicit collision restores near grass',(2048,6208) not in old and (2048,6208) in new),('unclassified visual-only generic model keeps legacy radius',(4096,6208) not in new),('total count increases',len(new)>len(old))]
for name,ok in checks:print(('PASS' if ok else 'FAIL'),name)
print('old count',len(old),'new count',len(new),'added',len(new-old),'removed',len(old-new),'fixture',root)
assert all(v for _,v in checks)

# Actual Generator cancellation and deterministic resume (same random seed).
import os
for mode in ('stopLoad','stopCell','stopSave','stopPaused','pauseCell'):
    target=root/(mode+'.esp'); target.write_bytes(b'ORIGINAL')
    env=dict(os.environ, MWGC_TEST_WRITE_CONTROL=mode)
    subprocess.run([sys.argv[1],str(root/'config1.ini'),str(root/'fixture.esp'),str(target),str(root/'openmw.cfg')],env=env,check=True,timeout=120)
    if mode=='pauseCell': assert target.read_bytes()==(root/'out1.esp').read_bytes(), 'pause changed deterministic output'
    else: assert target.read_bytes()==b'ORIGINAL', 'cancel changed existing output'
    assert not list(root.glob('.mwgc-write-*')), 'temporary output leaked'
    print('PASS actual generator',mode)
