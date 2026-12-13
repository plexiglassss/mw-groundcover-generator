"""Exercise actual Generator output on synthetic rock/static NIFs and ESPs.
No real Morrowind assets required. Pass the MWGroundcoverArchitectureSmoke exe.
"""
import math
import pathlib as p
import struct as s
import subprocess
import sys
import tempfile


def pack(fmt, *v): return s.pack('<'+fmt, *v)
def sub(t, d): return t.encode()+pack('I', len(d))+d
def rec(t, d): return t.encode()+pack('III', len(d), 0, 0)+d
def st(x): return x.encode()+b'\0'
def ns(x): return pack('I', len(x))+x.encode()


def nif(visual, collision=None):
    av = ns('')+pack('IIH', 0xffffffff, 0xffffffff, 0)+pack('3f9ff3fII', 0,0,0, 1,0,0,0,1,0,0,0,1, 1,0,0,0,0,0)
    def node(typ, children): return ns(typ)+av+pack('I', len(children))+b''.join(pack('I', i) for i in children)+pack('I', 0)
    def shape(i, quad):
        geom = pack('HI',4,1)+b''.join(pack('3f',*v) for v in quad)+pack('I4fIHIHI',0,0,0,0,1000,0,0,0,2,6)+pack('6HH',0,1,2,0,2,3,0)
        return ns('NiTriShape')+av+pack('II',i,0xffffffff)+ns('NiTriShapeData')+geom
    if collision is None:
        records = node('NiNode',[1])+shape(2,visual); count=3
    else:
        records = node('NiNode',[1,4])+node('RootCollisionNode',[2])+shape(3,collision)+shape(5,visual); count=6
    return b'NetImmerse File Format, Version 4.0.0.2\n'+pack('II',0x04000002,count)+records+pack('II',1,0)


def obj(id,path): return rec('STAT',sub('NAME',st(id))+sub('MODL',st(path)))
def ref(i,id,x,y,z=0,rz=0,scale=1):
    return sub('FRMR',pack('I',i))+sub('NAME',st(id))+sub('XSCL',pack('f',scale))+sub('DATA',pack('6f',x,y,z,0,0,rz))
def cell(cx,cy,refs): return rec('CELL',sub('NAME',st(''))+sub('DATA',pack('iii',0,cx,cy))+refs)
def land(cx,cy): return rec('LAND',sub('INTV',pack('ii',cx,cy))+sub('VHGT',pack('f',0)+bytes(65*65))+sub('VTEX',pack('256H',*([1]*256))))
def readpos(path):
    b=path.read_bytes(); off=0; out=set()
    while off<len(b):
        t=b[off:off+4]; n=s.unpack_from('<I',b,off+4)[0]; d=b[off+16:off+16+n]; off+=16+n
        if t!=b'CELL': continue
        j=0
        while j<len(d):
            typ=d[j:j+4]; ln=s.unpack_from('<I',d,j+4)[0]; dat=d[j+8:j+8+ln]; j+=8+ln
            if typ==b'DATA' and ln==24: out.add(tuple(round(v,3) for v in s.unpack('<6f',dat)[:2]))
    return out


BASE='''[global]
bLawnmower=1
bLawnmowerMeshClearance=1
bLawnmowerDeepClean=1
bLawnmowerArchitectureClearance=1
bLawnmowerPatches=1
fLawnmowerGeneratedFootprint=10
fLawnmowerPatchFootprint=14
fLawnmowerStaticFootprintPadding=12
iZPositionModifier=0
[grass_tex]
bPlaceGrass=1
iGap=32
sChance0=100
sMesh0=x/grass.nif
fMinHeight=-100
fMaxHeight=1000
fMaximumAngle=180
fPosMin=0
fPosMax=0
fSclMin=1
fSclMax=1
'''
with tempfile.TemporaryDirectory(prefix='static_footprint_fixture_') as tmp:
    root=p.Path(tmp); meshes=root/'data/meshes/x'; meshes.mkdir(parents=True)
    diamond=[(-100,0,120),(0,-100,120),(100,0,120),(0,100,120)]
    rectangle=[(-160,-48,120),(160,-48,120),(160,48,120),(-160,48,120)]
    collision=[(-32,0,-30),(32,0,-30),(32,0,30),(-32,0,30)]
    grass=[(-5,0,0),(5,0,0),(5,0,30),(-5,0,30)]
    (meshes/'boulder.nif').write_bytes(nif(diamond))
    (meshes/'rock_mixed.nif').write_bytes(nif(rectangle,collision))
    (meshes/'rock_renamed.nif').write_bytes(nif(diamond))
    (meshes/'rock_long.nif').write_bytes(nif([(-48,-160,120),(48,-160,120),(48,160,120),(-48,160,120)]))
    (meshes/'pillar.nif').write_bytes(nif(diamond))
    (meshes/'grass.nif').write_bytes(nif(grass))
    (root/'openmw.cfg').write_text(f'data="{root}/data"\n')
    defs=[('ex_ai_boulder07','boulder'),('ex_rock_mixed','rock_mixed'),('mod_thing_01','rock_renamed'),('ex_rock_long','rock_long'),('ex_rock_buried','boulder'),('ex_rock_missing','missing'),('nograss_medium','boulder'),('ex_pillar01','pillar')]
    refs=ref(1,defs[0][0],2048,2048)+ref(2,defs[1][0],4096,2048)+ref(3,defs[2][0],6144,2048)+ref(4,defs[3][0],8160,4096,0,math.pi/2,1.5)+ref(5,defs[4][0],2048,6144,-400)+ref(6,defs[5][0],4096,6144)+ref(7,defs[6][0],6144,6144)+ref(8,defs[7][0],6144,4096)
    fixture=root/'fixture.esp'; fixture.write_bytes(rec('TES3',sub('HEDR',pack('fI',1.3,0)+bytes(288)+pack('I',10)))+rec('LTEX',sub('NAME',st('grass_tex'))+sub('INTV',pack('I',0))+sub('DATA',st('grass.dds')))+b''.join(obj(id,'x/'+mesh+'.nif') for id,mesh in defs)+cell(0,0,refs)+cell(1,0,b'')+land(0,0)+land(1,0))
    def generate(label, config):
        ini=root/(label+'.ini'); ini.write_text(config); out=root/(label+'.esp')
        subprocess.run([sys.argv[1],str(ini),str(fixture),str(out),str(root/'openmw.cfg')],check=True,timeout=180)
        return readpos(out)
    enabled=BASE.replace('[global]','[global]\nbLawnmowerStaticFootprint=1')
    old=generate('old',BASE); new=generate('new',enabled)
    count=0
    def check(v, msg):
        global count
        if not v: raise AssertionError(msg)
        print('PASS',msg); count+=1
    check((2144,2144) not in old and (2144,2144) in new,'irregular rock: bare circular halo restored')
    check((2048,2048) not in new and (2112,2048) not in new,'visual-only elevated rock: no grass under it')
    check((4224,2048) in old and (4224,2048) not in new,'visible overhang wider than explicit collision protected')
    check((4288,2048) in new,'outside visible and collision footprint allowed')
    check((6144,2048) in old and (6144,2048) not in new,'mod-renamed rock identified via actual NIF basename')
    check((6240,2144) in new,'renamed rock diagonal exterior allowed')
    check((8352,4096) not in new,'rotated and scaled rock across CELL boundary blocks')
    check((8352,4224) in new,'outside rotated scaled rock in adjacent CELL allowed')
    check((2048,6144) not in old and (2048,6144) in new,'entirely buried rock no longer leaves bare halo')
    check((4160,6144) not in new and (4160,6144) not in old,'missing NIF retains old radius')
    check((6208,6144) not in new and (6208,6144) not in old,'explicit no-grass marker unchanged despite rock mesh')
    check((6144,4096) not in new and (6240,4192) in new,'compact pillar projection blocks underneath but not outside')
    check(generate('forced_neighbor',enabled.replace('bLawnmowerDeepClean=1','bLawnmowerDeepClean=0'))==new,'footprints retain cross-cell protection with legacy DeepClean off')
    check(generate('repeat',enabled)==new,'repeat deterministic')
    check(len(new)>len(old),'overall coverage improved')
    def under(x,y):
        return (abs(x-2048)+abs(y-2048)<=100 or (abs(x-4096)<=160 and abs(y-2048)<=48) or abs(x-6144)+abs(y-2048)<=100 or (abs(x-8160)<=240 and abs(y-4096)<=72) or abs(x-6144)+abs(y-4096)<=100)
    check(not any(under(*xy) for xy in new),'all generated base roots outside visible footprint union')
    jitter=enabled.replace('fPosMin=0','fPosMin=-15').replace('fPosMax=0','fPosMax=15')
    jit=generate('jitter',jitter)
    check(not any(under(*xy) for xy in jit),'final randomized roots outside all visible footprints')
    patch=jitter+'''bPatch0=1
sPatchName0=full_fixture
bPatchSuppressBase0=1
iPatchCellSize0=512
iPatchGap0=32
fPatchChance0=1
fPatchRadiusMin0=10000
fPatchRadiusMax0=10000
sPatchChance0_0=1
sPatchMesh0_0=x/grass.nif
fPatchPosMin0_0=-15
fPatchPosMax0_0=15
'''
    patchpos=generate('patch',patch)
    check(len(patchpos)>1000 and not any(under(*xy) for xy in patchpos),'randomized flower patch roots outside visible footprints')
    # An explicitly invalid safety setting must be rejected rather than silently ignored.
    bad=root/'bad.ini';bad.write_text(enabled.replace('fLawnmowerStaticFootprintPadding=12','fLawnmowerStaticFootprintPadding=-1'))
    check(subprocess.run([sys.argv[1],str(bad),str(fixture),str(root/'bad.esp'),str(root/'openmw.cfg')]).returncode!=0,'negative safety padding rejected')
    print('Static footprint smoke:',count,'checks passed; old',len(old),'new',len(new),'added',len(new-old),'removed',len(old-new))
