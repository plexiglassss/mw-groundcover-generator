"""Actual Generator end-to-end reference and sparse-density tests (synthetic content)."""
import pathlib as p, struct as s, subprocess, sys, tempfile
P=p.Path
exe=sys.argv[1]
def pack(fmt,*v): return s.pack('<'+fmt,*v)
def sub(t,d): return t.encode()+pack('I',len(d))+d
def rec(t,d): return t.encode()+pack('III',len(d),0,0)+d
def st(x):return x.encode()+b'\0'
def header(*masters): return rec('TES3',sub('HEDR',pack('fI',1.3,0)+bytes(288)+pack('I',10))+b''.join(sub('MAST',st(m))+sub('DATA',pack('Q',0)) for m in masters))
def ref(i,x,y,id='ex_house',deleted=False):
    return sub('FRMR',pack('I',i))+(sub('DELE',pack('I',0)) if deleted else sub('NAME',st(id))+sub('DATA',pack('6f',x,y,16,0,0,0)))
def moved(i,cx,cy,x,y,deleted=False):return sub('MVRF',pack('I',i))+sub('CNDT',pack('ii',cx,cy))+ref(i,x,y,deleted=deleted)
def cell(cx,cy,refs):return rec('CELL',sub('NAME',st(''))+sub('DATA',pack('iii',0,cx,cy))+refs)
def land(cx,cy):return rec('LAND',sub('INTV',pack('ii',cx,cy))+sub('VHGT',pack('f',0)+bytes(65*65))+sub('VTEX',pack('256H',*([1]*256))))
def readrefs(path):
    b=path.read_bytes();off=0;out=[]
    while off<len(b):
        t=b[off:off+4]; n=s.unpack_from('<I',b,off+4)[0]; d=b[off+16:off+16+n]; off+=16+n
        if t!=b'CELL':continue
        j=0
        while j<len(d):
            typ=d[j:j+4]; ln=s.unpack_from('<I',d,j+4)[0]; dat=d[j+8:j+8+ln];j+=8+ln
            if typ==b'DATA' and ln==24:out.append(tuple(round(v,2) for v in s.unpack('<6f',dat)[:2]))
    return out
ini='''[global]
bLawnmower=1
bLawnmowerMeshClearance=0
bLawnmowerDeepClean=1
iZPositionModifier=0
[grass_tex]
bPlaceGrass=1
iGap=64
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
lt=rec('LTEX',sub('NAME',st('grass_tex'))+sub('INTV',pack('I',0))+sub('DATA',st('grass.dds')))
with tempfile.TemporaryDirectory(prefix='coverage_fixture_') as d:
    r=P(d); (r/'openmw.cfg').write_text('')
    a=r/'base.esm';b=r/'other.esm';c=r/'patch.esp';e=r/'final.esp'
    a.write_bytes(header()+lt+cell(0,0,ref(1,1024,1024)+ref(2,2048,1024)+ref(3,3072,1024)+ref(4,4096,1024)+ref(5,5120,1024))+cell(1,0,b'')+land(0,0)+land(1,0))
    # Same local refnum as base.esm, but different owning plugin. A duplicate CELL
    # in the same plugin must not discard its first set of references.
    b.write_bytes(header()+cell(0,0,ref(1,1024,3072))+cell(0,0,ref(2,2048,3072)))
    c.write_bytes(header('other.esm','BASE.ESM')+cell(0,0,ref(0x02000001,0,0,deleted=True)+ref(0x02000002,2048,5120)+moved(0x02000003,1,0,9216,1024)+moved(0x02000004,1,0,10240,1024)+moved(0x02000005,1,0,11264,1024)))
    e.write_bytes(header('base.esm','other.esm','patch.esp')+cell(0,0,moved(0x01000004,1,0,12288,1024)+ref(0x01000005,0,0,deleted=True)+ref(0x03000001,7168,7168)+ref(0x04000001,6144,6144)))
    count=0
    def check(condition,name):
        global count
        if not condition:raise AssertionError(name)
        print('PASS',name);count+=1
    def generate(label,cfg,inputs):
        f=r/(label+'.ini');f.write_text(cfg);target=r/(label+'.esp')
        subprocess.run([exe,str(f),str(inputs[0]),str(target),str(r/'openmw.cfg'),*[str(x) for x in inputs[1:]]],check=True)
        return readrefs(target)
    pre=set(generate('before',ini,[a,b])); post=set(generate('after',ini,[a,b,c,e]))
    for x in (1024,2048,3072,4096,5120):check((x,1024) not in pre and (x,1024) in post,f'old object location {x} restored')
    for xy in [(1024,3072),(2048,3072),(2048,5120),(9216,1024),(12288,1024),(7168,7168),(6144,6144)]:check(xy not in post,f'winning or unrelated object still blocks {xy}')
    check((10240,1024) in post,'superseded moved destination no longer blocks')
    check((11264,1024) in post,'deleted moved object destination no longer blocks')
    # A one-cell fixture provides 256 independent tile gates and exactly one candidate per accepted tile.
    flat=r/'flat.esm';flat.write_bytes(header()+lt+cell(0,0,b'')+land(0,0))
    base=ini.replace('bLawnmower=1','bLawnmower=0')
    for gap,lo,hi in [(530,235,256),(630,175,235)]:
        cfg=base.replace('iGap=64',f'iGap={gap}')
        n=len(generate('gap'+str(gap),cfg,[flat]));check(lo<=n<=hi,f'corrected sparse base rate at {gap}: {n}/256')
    for chance,expected in [(0,0),(1,256)]:
        cfg=base.replace('iGap=64',f'iGap=530\nfSparseTileChance={chance}')
        check(len(generate('chance'+str(chance),cfg,[flat]))==expected,f'explicit base chance {chance}')
    # Suppress base in a patch covering all of the fixture; one patch mesh per admitted tile.
    patch=base.replace('iGap=64','iGap=512')+'''bPatch0=1
sPatchName0=full_fixture
iPatchCellSize0=512
iPatchGap0=530
fPatchChance0=1
fPatchRadiusMin0=10000
fPatchRadiusMax0=10000
bPatchSuppressBase0=1
sPatchChance0_0=1
sPatchMesh0_0=x/grass.nif
'''
    n=len(generate('patchDefault',patch,[flat]));check(235<=n<=256,f'corrected sparse patch rate: {n}/256')
    for chance,expected in [(0,0),(1,256)]:
        check(len(generate('patchChance'+str(chance),patch+f'fPatchSparseTileChance0={chance}\n',[flat]))==expected,f'explicit patch chance {chance}')
    for label,bad in [('badChance','fSparseTileChance=garbage'),('negativeChance','fSparseTileChance=-0.5'),('largeChance','fSparseTileChance=1.5')]:
        f=r/(label+'.ini');f.write_text(base+bad+'\n')
        result=subprocess.run([exe,str(f),str(flat),str(r/(label+'.esp')),str(r/'openmw.cfg')]);check(result.returncode!=0,label+' rejected')
    print('Coverage generator smoke:',count,'checks passed')
