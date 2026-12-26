"""The installer's own looks, from the user's console: Settings' layouts, pictures, letters and sounds, as the installer
draws and plays them (installer.cpp). Run on the user's PC, with nothing but their files.

    python looks.py --titles <nand>/title [--keys aes_keys.txt] --out <folder>
    python looks.py --dialog <HOME Menu's romfs> --font <home-menu-font.bcfnt> --out <folder>

The second: only the HOME Menu's own dialog, for the notice the host shows where the menu isn't (preparing_popup.h).

It writes screens.txt (layouts as rectangles: L a layout, Q a piece, T a text's place, B what can be touched, G a letter,
N a picture's name), t<n>.rgba and sounds.bcsar.
"""
import argparse
import functools
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

KIT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(KIT / 'home_menu'), str(KIT / 'tools')]
from make_font import lz11
from settings_port import unpack

SETTINGS, FONT = '00021000', '00014002'


def of_the_console(titles, keys, work):
    """Settings' files, and the console's font."""
    given = ['--keys', keys or 'none']
    for script, more in (('extract_system_apps.py', ['--category', '00040010', '--nand', titles / '00040010', '--only', SETTINGS]),
                         ('extract_system_data.py', ['--nand', titles, '--only', '0004009b' + FONT])):
        done = subprocess.run([sys.executable, str(KIT / 'tools' / script), *map(str, more + given), '--out', str(work / script[8:-3])], capture_output=True, text=True,
                              stdin=subprocess.DEVNULL, creationflags=0x08000000)
        if done.returncode:
            sys.exit(done.stdout + done.stderr)
    from unpack import regions, romfs_files
    cfa = (work / f'system_data/0004009b{FONT}.cfa').read_bytes()
    at, size = regions(cfa)[1]
    romfs_files(cfa[at:at + size], work / 'font')
    files = {}
    settings = work / f'system_apps/00040010{SETTINGS}/romfs'
    for archive in sorted(settings.rglob('*_LZ.bin')):
        data = lz11(archive.read_bytes())
        if data[:4] == b'darc':
            for name, file in unpack(data).items():
                files.setdefault(Path(name).name, (archive.name, file))
    return files, lz11((work / 'font/cbf_std.bcfnt.lz').read_bytes()), settings / 'sound/mset.bcsar'


ap = argparse.ArgumentParser()
ap.add_argument('--titles', type=Path)
ap.add_argument('--dialog', type=Path)
ap.add_argument('--font', type=Path)
ap.add_argument('--launcher', type=Path, nargs=2, metavar=('MENU_ROMFS', 'SETTINGS_ROMFS'))  # the launcher's pieces (launcher/ui.h)
ap.add_argument('--keys')
ap.add_argument('--out', type=Path, required=True)
a = ap.parse_args()
OUT, a_dialog, a_launcher = a.out, a.dialog, a.launcher
OUT.mkdir(parents=True, exist_ok=True)
if a.launcher:
    D = {}
    for archive in ('progbar_LZ.bin', 'waiticon_LZ.bin', 'launcher_LZ.bin', 'petit_LZ.bin', 'hud_LZ.bin', 'MyMenu_LZ.bin'):
        for name, file in unpack(lz11((a.launcher[0] / archive).read_bytes())).items(): D.setdefault(Path(name).name, (archive, file))
    for path in sorted(a.launcher[1].rglob('*_LZ.bin')):
        data = lz11(path.read_bytes())
        if data[:4] == b'darc':
            for name, file in unpack(data).items(): D.setdefault('S:' + Path(name).name, (path.name, file))
    LETTERS = a.font.read_bytes()
    shutil.copyfile(a.launcher[0] / 'sound/menu.bcsar', OUT / 'sounds.bcsar')
elif a.dialog:
    D = {Path(name).name: (archive, file) for archive in ('sequence_LZ.bin', 'dialog_LZ.bin', 'progbar_LZ.bin', 'waiticon_LZ.bin')
         for name, file in unpack(lz11((a.dialog / archive).read_bytes())).items()}
    LETTERS = a.font.read_bytes()
else:
  with tempfile.TemporaryDirectory() as work:
    D, LETTERS, SOUNDS = of_the_console(a.titles, a.keys, Path(work))
    shutil.copyfile(SOUNDS, OUT / 'sounds.bcsar')

MOR=[(sum(((i>>(2*b))&1)<<b for b in range(3)),sum(((i>>(2*b+1))&1)<<b for b in range(3))) for i in range(64)]
def etc(d,alpha):
    T=[(2,8),(5,17),(9,29),(13,42),(18,60),(24,80),(33,106),(47,183)]
    a=int.from_bytes(d[:8],'little') if alpha else None; v=int.from_bytes(d[-8:],'little'); px={}
    diff=v>>33&1; flip=v>>32&1; t=(v>>37&7,v>>34&7); c=[]
    ch=[(v>>56&255),(v>>48&255),(v>>40&255)]
    if diff:
        b1=[x>>3 for x in ch]; b2=[(x>>3)+((x&7)-8 if x&4 else x&7) for x in ch]; c=[[(x<<3|x>>2)&255 for x in b1],[(x<<3|x>>2)&255 for x in b2]]
    else: c=[[(x>>4)*17 for x in ch],[(x&15)*17 for x in ch]]
    for x in range(4):
        for y in range(4):
            i=x*4+y; s=(y>=2) if flip else (x>=2); m=T[t[s]][v>>i&1]; m=-m if v>>(i+16)&1 else m
            px[x,y]=tuple(max(0,min(255,q+m)) for q in c[s])+((a>>(i*4)&15)*17 if alpha else 255,)
    return px
def dec(d,w,h,f):
    W=max(8,1<<(w-1).bit_length()); H=max(8,1<<(h-1).bit_length()); im=bytearray(W*H*4); p=0
    bpp={0:8,1:8,2:8,3:16,4:16,5:16,6:24,7:16,8:16,9:32,10:4,11:8,12:4,13:4,18:4,19:4}[f]
    for ty in range(0,H,8):
        for tx in range(0,W,8):
            if f in(10,11):
                n=16 if f==11 else 8
                for k in range(4):
                    bx,by=tx+(k&1)*4,ty+(k>>1)*4
                    for (x,y),c in etc(d[p:p+n],f==11).items(): im[((by+y)*W+bx+x)*4:((by+y)*W+bx+x)*4+4]=bytes(c)
                    p+=n
                continue
            for i,(x,y) in enumerate(MOR):
                if bpp==4: b=d[p+i//2]>>(4*(i&1))&15
                else: q=p+i*bpp//8; v=int.from_bytes(d[q:q+bpp//8],'little')
                if f==0:c=(v,v,v,255)
                elif f==1:c=(255,255,255,v)
                elif f==2:l=(v>>4)*17;c=(l,l,l,(v&15)*17)
                elif f==3:l=v>>8;c=(l,l,l,v&255)
                elif f==5:c=((v>>11)*255//31,(v>>5&63)*255//63,(v&31)*255//31,255)
                elif f==6:c=(v>>16,v>>8&255,v&255,255)
                elif f==7:c=((v>>11)*255//31,(v>>6&31)*255//31,(v>>1&31)*255//31,(v&1)*255)
                elif f==8:c=((v>>12)*17,(v>>8&15)*17,(v>>4&15)*17,(v&15)*17)
                elif f==9:c=(v>>24,v>>16&255,v>>8&255,v&255)
                elif f in(12,18):c=(b*17,)*3+(255,)
                elif f in(13,19):c=(255,255,255,b*17)
                else:c=(255,0,255,255)
                j=((ty+y)*W+tx+x)*4; im[j:j+4]=bytes(c)
            p+=8*bpp
    r=bytearray()
    for y in range(h): r+=im[y*W*4:(y*W+w)*4]
    return bytes(r)
def secs(v):
    hs,=struct.unpack_from('<H',v,6); n,=struct.unpack_from('<I',v,16); p=hs; r=[]
    for _ in range(n):
        s,=struct.unpack_from('<I',v,p+4); r.append((v[p:p+4].decode(),v[p:p+s])); p+=s
    return r
def mats_of(b):
    n,=struct.unpack_from('<I',b,8); r=[]
    for o in struct.unpack_from(f'<{n}I',b,12):
        nm=b[o:o+20].rstrip(b'\0').decode('latin1'); col=[tuple(b[o+20+4*i:o+24+4*i]) for i in range(7)]; fl,=struct.unpack_from('<I',b,o+48)
        q=o+52; tx=[]; srt=[]
        for i in range(fl&3): tx.append(struct.unpack_from('<HBB',b,q)); q+=4
        for i in range(fl>>2&3): srt.append(struct.unpack_from('<5f',b,q)); q+=20
        cg=fl>>4&3; cgs=list(b[q:q+4*cg]); q+=4*cg
        tev=[]
        for i in range(fl>>6&7): tev.append(b[q:q+12].hex()); q+=12
        r.append((nm,col,fl,tx,srt,cgs,tev,b[q:q+24].hex()))
    return r
@functools.cache
def animation(n): return anim(D,n)
def anim(d,n):
    r=[]
    for t,b in secs(d[n+'.bclan'][1]):
        if t!='pai1': continue
        fr,loop,nt,na,eo=struct.unpack_from('<HBxHHI',b,8)
        for o in struct.unpack_from(f'<{na}I',b,eo):
            nm=b[o:o+20].rstrip(b'\0').decode(); nn,m=b[o+20],b[o+21]
            for q in struct.unpack_from(f'<{nn}I',b,o+24):
                q+=o; mg=b[q:q+4].decode(); c=b[q+4]
                for z in struct.unpack_from(f'<{c}I',b,q+8):
                    z+=q; ix,tg,ct,kn,ko=struct.unpack_from('<BBHHxxI',b,z)
                    ks=[struct.unpack_from('<3f',b,z+ko+12*k) if ct==2 else struct.unpack_from('<fH',b,z+ko+8*k)+(0,) for k in range(kn)]
                    r.append((nm,m,mg,tg,ix,ct,ks))
    return r
TX={}; L=[]; MIR={}
@functools.cache
def raw(n):
    v=D[n][1]; f=v[-40:]; assert f[:4]==b'CLIM',n
    w,h,fm=struct.unpack_from('<HHI',v,len(v)-40+0x1c); p=bytearray(dec(v[:-40],w,h,fm))
    if fm in(1,13,19):
        for c in range(3): p[c::4]=bytes(w*h)  # the console's alpha textures are black
    return w,h,bytes(p)
def save(k,w,h,px,wrap=0):
    if k not in TX: TX[k]=len(TX); (OUT/f't{TX[k]}.rgba').write_bytes(struct.pack('<HHI',w,h,wrap)+px)
    return TX[k]
def tex(m,T):
    nm,col,fl,tx,*_=m; b,w=col[0],col[1]
    if not tx: return save(('solid',w),4,4,bytes(w)*16)
    n=T[tx[0][0]]; W,Hh,p=raw(n); wrap=(tx[0][1]&3)|(tx[0][2]&3)<<2
    o=bytearray(len(p))
    for c in range(4):
        t=bytes((b[c]*(255-i)+w[c]*i+127)//255 for i in range(256)); o[c::4]=p[c::4].translate(t)
    if wrap&3==2: # mirrored: baked twice as large, repeated
        q=bytearray()
        for y in range(Hh):
            l=bytes(o[y*W*4:(y+1)*W*4]); q+=l+b''.join(l[x*4:x*4+4] for x in range(W-1,-1,-1))
        o=q
    if wrap>>2==2:
        z=(8 if wrap&3==2 else 4)*W; o=bytes(o)+b''.join(bytes(o[y*z:(y+1)*z]) for y in range(Hh-1,-1,-1))
    mu,mv=wrap&3==2,wrap>>2==2
    MIR[(n,b,w,wrap)]=(mu,mv)
    k=save((n,b,w,wrap),W*(1+mu),Hh*(1+mv),bytes(o),(1 if wrap&3 else 0)|(4 if wrap>>2 else 0)); MIR[k]=(mu,mv); return k
def combined(m,T,w,h,uvs,cs): # two textures mixed by the material's own combiner stages, as the GPU does: a picture of the pane, 2 pixels to one
    col=m[1]; W,H=2*w,2*h; px=bytearray(); units=[]; seen={}
    for i,(n,a,b) in enumerate(m[3]):
        tw,th,p=raw(T[n]); units.append((tw,th,p,a&3,b&3,uvs[m[5][4*i+1]]))
    def coordinate(i,n,wrap):
        if wrap==0: return min(max(i,0),n-1)
        if wrap==1: return i%n
        i%=2*n; return i if i<n else 2*n-1-i
    @functools.lru_cache(None) # the pattern repeats and the edges stretch: few different ones
    def sample(i,u,v):
        tw,th,p,ws,wt,_=units[i]
        x0,y0=int(u//1),int(v//1); fx,fy=u-x0,v-y0; r=[0]*4
        for dx,dy,k in((0,0,(1-fx)*(1-fy)),(1,0,fx*(1-fy)),(0,1,(1-fx)*fy),(1,1,fx*fy)):
            q=(coordinate(y0+dy,th,wt)*tw+coordinate(x0+dx,tw,ws))*4
            for c in range(4): r[c]+=p[q+c]*k/255
        return r
    def place(i,x,y): # in its texture's pixels; past the edge of one that isn't repeated, the edge
        tw,th,_,ws,wt,uv=units[i]; u=(uv[0]*(1-x)+uv[2]*x)*tw-.5; v=(uv[1]*(1-y)+uv[5]*y)*th-.5
        if ws==0: u=min(max(u,0),tw-1)
        if wt==0: v=min(max(v,0),th-1)
        return round(u,4),round(v%th if wt==1 else v,4)
    def mix(mode,a,b,c):
        v=a if mode==0 else a*b if mode==1 else a+b if mode==2 else a+b-.5 if mode==3 else a*c+b*(1-c) if mode==4 else a-b if mode==5 else (a+b)*c if mode==6 else a*b+c
        return min(max(v,0),1)
    stages=[struct.unpack('<IIBBBB',bytes.fromhex(t))[:3] for t in m[6]]; colours=[[v/255 for v in c] for c in col]
    corner=[[v/255 for v in bytes.fromhex(c)] for c in cs]
    for y in range(H):
        for x in range(W):
            fx,fy=(x+.5)/W,(y+.5)/H; at_=tuple(place(i,fx,fy) for i in range(len(units))); key=at_,y if cs[0]!=cs[2] else 0
            if key in seen: px+=seen[key]; continue
            t=[sample(i,*p) for i,p in enumerate(at_)]
            light=[(corner[0][c]*(1-fx)+corner[1][c]*fx)*(1-fy)+(corner[2][c]*(1-fx)+corner[3][c]*fx)*fy for c in range(4)]
            now=light; kept=colours[0]
            for rgb,alpha,k in stages: # sources: textures, 4 a constant, 5 the pane's colours, 6 the stage before, 7 what was kept
                def source(n,k): return t[n] if n<len(t) else colours[k] if n==4 else light if n==5 else now if n==6 else kept
                three=[]; one=[]
                for i in range(3):
                    s=source(rgb>>4*i&15,k&15); o=rgb>>12+4*i&15; v=s[:3] if o<2 else [s[(3,0,1,2)[o//2-1]]]*3; three.append([1-q for q in v] if o&1 else v)
                    s=source(alpha>>4*i&15,k>>4); o=alpha>>12+4*i&15; v=s[(3,0,1,2)[o//2]]; one.append(1-v if o&1 else v)
                before=now; now=[mix(rgb>>24&15,*(three[i][c] for i in range(3))) for c in range(3)]+[mix(alpha>>24&15,*one)]
                kept=(before if rgb>>30&1 else kept)[:3]+[(before if alpha>>30&1 else kept)[3]]
            seen[key]=bytes(round(v*255) for v in now); px+=seen[key]
    return save(('combined',m[0],w,h,tuple(col[0]),tuple(col[1]),tuple(m[3])),W,H,bytes(px))
def at(ks,f,ct):
    if ct==1:
        v=ks[0][1]
        for k in ks:
            if k[0]<=f: v=k[1]
        return v
    if f<=ks[0][0]: return ks[0][1]
    for a,b in zip(ks,ks[1:]):
        if a[0]<=f<b[0]:
            d=b[0]-a[0]; t=(f-a[0])/d; return a[1]*(2*t**3-3*t*t+1)+b[1]*(3*t*t-2*t**3)+a[2]*d*(t**3-2*t*t+t)+b[2]*d*(t**3-t*t)
    return ks[-1][1]
def export(name,out=None,anim=None,frame=0,show=(),hide=(),only=None,mats=None,side=None):
    A={}
    for nm,m,mg,tg,ix,ct,ks in (animation(anim) if anim else []):
        if side is None or nm.endswith(side): A.setdefault((nm,m),[]).append((mg,tg,at(ks,frame,ct)))
    L.append(f'L {out or name}'); T=[];M=[];st=[(0,0,1,1,1,True,only is None)]; last=st[0]
    for t,b in secs(D[name+'.bclyt'][1]):
        if t=='txl1': n,=struct.unpack_from('<I',b,8); T=[b[12+o:].split(b'\0')[0].decode() for o in struct.unpack_from(f'<{n}I',b,12)]
        elif t=='mat1':
            M=[]
            for m in mats_of(b):
                c=[list(x) for x in m[1]]
                for mg,tg,v in A.get((m[0].rstrip(),1),[]):
                    if mg=='CLMC' and tg<8: c[tg//4][tg%4]=max(0,min(255,round(v)))
                for k,v in (mats or {}).items():
                    if m[0].startswith(k): c[1][:3]=v
                M.append((m[0],[tuple(x) for x in c])+m[2:])
        elif t=='pas1': st.append(last)
        elif t=='pae1': last=st.pop()
        elif t in('pan1','pic1','txt1','wnd1','bnd1'):
            fl,org,al,_=b[8:12]; nm=b[12:28].rstrip(b'\0').decode('latin1'); f=list(struct.unpack_from('<10f',b,0x24)); vis=fl&1
            for mg,tg,v in A.get((nm,0),[]):
                if mg=='CLPA': f[tg]=v
                elif mg=='CLVI': vis=v
                elif mg=='CLVC' and tg==16: al=v
            if nm in show: vis,al=1,al or 255
            if nm in hide: vis=0
            px,py,sx,sy,pa,pv,inc=st[-1]
            x,y=px+f[0]*sx,py-f[1]*sy; sx*=f[6]; sy*=f[7]; a=pa*al/255; v=bool(pv and vis); inc=inc or nm in (only or ())
            if nm=='RootPane': x=y=0
            last=(x,y,sx,sy,a,v,inc)
            if t in('pan1',) or not v or not inc: 
                continue
            w,h=f[8],f[9]; ox,oy=org%3,org//3
            def quad(m,x0,y0,w0,h0,uv,cs):  # local pane coordinates, y down
                X0,Y0,W0,H0=x+x0*sx,y+y0*sy,w0*sx,h0*sy
                srt=M[m][4]
                if srt and tuple(srt[0])!=(0,0,0,1,1): uv=[q*srt[0][3+i%2]+srt[0][i%2] for i,q in enumerate(uv)]
                k=tex(M[m],T); mu,mv=MIR.get(k,(0,0)); uv=[q/(2 if (mv if i&1 else mu) else 1) for i,q in enumerate(uv)]
                L.append('Q %d %g %g %g %g %s %s %g'%(k,X0,Y0,W0,H0,' '.join('%g'%q for q in uv),' '.join(cs),a))
            lx,ty=-w*ox/2,-h*oy/2
            if t=='bnd1': L.append('B %g %g %g %g'%(x+lx*sx,y+ty*sy,w*sx,h*sy)); continue
            if t=='pic1':
                m,n=struct.unpack_from('<HH',b,0x5c); uv=struct.unpack_from('<8f',b,0x60) if n else (0,0,1,0,0,1,1,1)
                cs=[b[0x4c+4*i:0x50+4*i].hex() for i in range(4)]
                if a_dialog and M[m][6] and len(M[m][3])>1:
                    k=combined(M[m],T,round(w),round(h),[struct.unpack_from('<8f',b,0x60+32*i) for i in range(n)],cs)
                    L.append('Q %d %g %g %g %g 0 0 1 0 0 1 1 1 %s %g'%(k,x+lx*sx,y+ty*sy,w*sx,h*sy,' '.join(['ffffffff']*4),a))
                else: quad(m,lx,ty,w,h,uv,cs)
            if t=='wnd1':
                co,fo=struct.unpack_from('<II',b,0x60); cs=[b[co+4*i:co+4+4*i].hex() for i in range(4)]; m,n=struct.unpack_from('<HH',b,co+16)
                uv=struct.unpack_from('<8f',b,co+20) if n else (0,0,1,0,0,1,1,1)
                fr,=struct.unpack_from('<I',b,fo); fm,=struct.unpack_from('<H',b,fr); fw,fh,_=raw(T[M[fm][3][0][0]])
                quad(m,lx+fw,ty+fh,w-2*fw,h-2*fh,uv,cs); W=['ffffffff']*4; e=1-.5/fw; g=1-.5/fh
                for qx,qw,u0,u1 in((lx,fw,0,1),(lx+fw,w-2*fw,e,e),(lx+w-fw,fw,1,0)):
                    for qy,qh,v0,v1 in((ty,fh,0,1),(ty+fh,h-2*fh,g,g),(ty+h-fh,fh,1,0)):
                        if (u0==u1 and v0==v1) or qw<=0 or qh<=0: continue
                        quad(fm,qx,qy,qw,qh,(u0,v0,u1,v0,u0,v1,u1,v1),W)
            if t=='txt1':
                m,=struct.unpack_from('<H',b,0x50); org2,la=b[0x54],b[0x55]; ssx,ssy,cs,ls=struct.unpack_from('<4f',b,0x64)
                c=M[m][1][1]; L.append('T %s %g %g %g %g %d %d %g %g %g %02x%02x%02x %g'%(nm,x+(lx+w/2)*sx,y+(ty+h/2)*sy,w,h,org2,la,ssx,ssy,ls,*c[:3],a))
if a.launcher:  # whole pieces, their halves and corners mirrored: ui.h stretches them by their middle
    def piece(name, source, sides='', crop=None):
        w, h, p = raw(source + '.bclim')
        if struct.unpack_from('<I', D[source + '.bclim'][1], len(D[source + '.bclim'][1]) - 8)[0] in (1, 13, 19): p = bytearray(p); p[0::4] = p[1::4] = p[2::4] = b'\xff' * (w * h); p = bytes(p)
        rows = [p[y * w * 4:(y + 1) * w * 4] for y in range(h)]
        if crop: rows, w = [q[crop[0] * 4:crop[2] * 4] for q in rows[crop[1]:crop[3]]], crop[2] - crop[0]
        back = lambda q: b''.join(q[x * 4:x * 4 + 4] for x in range(len(q) // 4 - 1, -1, -1))
        if 'l' in sides: rows = [back(q) + q for q in rows]   # it is the right half
        if 'r' in sides: rows = [q + back(q) for q in rows]   # the left one
        if 'd' in sides: rows = rows + rows[::-1]             # the upper one
        L.append('N %s %d' % (name, save(('piece', name), len(rows[0]) // 4, len(rows), b''.join(rows))))
    piece('card', 'LncIcon_11', 'l'); piece('ring', 'LncIconRing_10', 'rd'); piece('plate', 'S:BtnTemp')
    piece('track', 'S:HudNetModeOff_00'); piece('lines', 'BgLine'); piece('folder', 'LncFolder_11'); piece('cursor', 'LncCsr_41', 'rd'); piece('glow', 'LncCsrShdw_44', 'rd')
    for name, source in (('library', 'S:IconDataMa'), ('home', 'IllustMyMenu_00'), ('screens', 'S:I_OCAM_J'), ('touch', 'S:I_Touch'), ('settings', 'S:IconTop'),
                         ('wrench', 'S:I_Petit'), ('date', 'S:I_Date'), ('note', 'S:I_Sound'), ('search', 'Icon_ZoomIn'), ('box', 'S:I_Trans'), ('basic', 'S:IconBasic'),
                         ('phone', 'S:3Dset_02'), ('sparkle', 'S:I_3DTest'), ('gift', 'LncIconGift_48')): piece(name, source)
elif a.dialog: # its window with one button (as it is, and pressed), and the text over the bar
    export('Dlg_A_D_01', 'window', 'Dlg_A_D_02_Select', 0, side='_00'); export('Dlg_A_D_01', 'window.on', 'Dlg_A_D_02_Select', 1, side='_00')
    export('DlgProgBar_00', 'progress')
else:
    export('Bg_D_00'); export('Bg_U_00')
    # the buttons: as they are, pressed (.on) and let go, still lit (.lit), as their own animations leave them
    for b in('B_L','B_M','B_S'):
        if b+'_Select.bclan' in D: export(b,b,b+'_Select',0); export(b,b+'.on',b+'_Select',1); export(b,b+'.lit',b+'_Decide',5)
    export('T_OnOff','T_OnOff','T_OnOff_Select',0,hide=('Null_Decide',)); export('T_OnOff','T_OnOff.on','T_OnOff_Select',1,hide=('Null_Decide',))
    for f in range(16): export('T_OnOff',f'T_OnOff.set{f}','T_OnOff_Decide',f,show=('Null_Decide',) if f else (),hide=() if f else ('Null_Decide',)) # its brackets closing in
    # those at the foot
    for n,l,o in(('left','Base_D_01',('Picture_00','Bounding_00')),('right','Base_D_01',('Picture_01','Bounding_01')),('whole','TopBase_D_00',None)):
        a='Base_D_02'
        export(l,'Foot.'+n,a+'_Select',0,only=o); export(l,'Foot.'+n+'.on',a+'_Select',1,only=o); export(l,'Foot.'+n+'.lit',a+'_Decide',5,only=o)
    export('CommonBG_U_00',show=('Null_00',)); export('TopText_U_00'); export('TextBG_U_00'); export('MessageOnly_D_00'); export('Btn2Text_D_00',show=('Null_00',))
    export('Dialog_D_02'); export('Dialog_D_02','Dialog_D_02.0','Dialog_D_02_Select',1,side='_00'); export('Dialog_D_02','Dialog_D_02.1','Dialog_D_02_Select',1,side='_01')
    export('Dialog_D_05',hide=('P_ProgBar',)); export('DlgMask_D_00','DlgMask_D_00','DlgMask_D_00_FadeIn',20)
    # the shine that crosses the large icon now and then (IconLoop, its frames 360 to 385)
    wi_,hi_,ic=raw('IconTop.bclim'); wr,hr,rf=raw('IconTopReflex.bclim')
    sh=bytearray(); shines=max(rf[0::4])
    for f in range(26):
        t=-1+2*(3*(f/25)**2-2*(f/25)**3)
        for y in range(hi_):
            v=(y+.5)/hi_+t
            for x in range(wi_):
                q=(min(hr-1,int(v*hr))*wr+min(wr-1,int((x+.5)/wi_*wr)))*4 if 0<=v<1 else -1; r=(max(rf[q],rf[q+1]) if shines else rf[q+3]) if q>=0 else 0
                r=int(r*.3); sh+=bytes((r,r,int(r*.85),ic[(y*wi_+x)*4+3]))
    L.append('N shine %d'%save('shine',wi_,hi_*26,bytes(sh),16))
    w_,h_,c_=raw('CTR.bclim');  L.append('N console %d'%save('console',w_,h_,c_))
    for k in sorted(D):
        if k.startswith('Icon') and k.endswith('.bclyt') : export(k[:-6])
# progress bar: 16 positions of its stripes, and the empty one
_,_,al=raw('ProgBarMask.bclim'); _,_,st_=raw('ProgBar.bclim')
def mask(x,y):
    u=x+32; u=255-u if u>127 else u; v=y if y<8 else 15-y; return al[(v*128+u)*4+3]
emp=bytearray(); ful=bytearray()
for p in range(17):
    for y in range(16):
        for x in range(192):
            m=mask(x,y)
            if p==16: emp+=bytes((65,100,108,m))
            else:
                s=st_[((y*10//16)*16+(x-p)%16)*4]; k=1-.0*y; c=[(a*(255-s)+b*s)//255 for a,b in((70,140),(207,240),(235,255))]; q=1 if y<8 else 1-(y-8)*.05
                ful+=bytes([int(z*q) for z in c]+[m])
L.append('N bar %d'%save('bar',192,256,bytes(ful))); L.append('N empty %d'%save('empty',192,16,bytes(emp)))
_,_,a0=raw('WaitIcon00.bclim'); _,_,a1=raw('WaitIcon01.bclim'); wi=bytearray()
def rot(p,r,x,y):
    for _ in range(r%4): x,y=y,15-x
    return p[(y*16+x)*4],p[(y*16+x)*4+3]
for i in range(16):
    f=i*2; ph=f%8; w=abs(ph-4)/4; r0=((f+4)//8); r1=f//8
    for y in range(16):
        for x in range(16):
            v=(rot(a0,r0,x,y)[0]*w+rot(a1,r1,x,y)[0]*(1-w))/255; al_=a0[(y*16+x)*4+3]
            wi+=bytes((int(65+36*v),int(100+127*v),int(108+145*v),al_))
L.append('N wait %d'%save('wait',16,256,bytes(wi)))
# the console's font: Latin letters and the signs the pages use
d=LETTERS; q=struct.unpack_from('<H',d,6)[0]; cm={}; cw={}; sheet=None
while q<len(d):
    t=d[q:q+4]; s,=struct.unpack_from('<I',d,q+4)
    if t==b'TGLP': cwid,chei,base,_,ssz,ns,fm,cols,rows,sw,sh,so=struct.unpack_from('<BBBBIHHHHHHI',d,q+8)
    if t==b'CWDH':
        a,b_=struct.unpack_from('<HH',d,q+8)
        for i in range(b_-a+1): cw[a+i]=struct.unpack_from('<bBB',d,q+16+3*i)
    if t==b'CMAP':
        a,b_,ty=struct.unpack_from('<HHH',d,q+8)
        for c in range(a,b_+1):
            if ty==0: g=c-a+struct.unpack_from('<H',d,q+20)[0]
            elif ty==1: g,=struct.unpack_from('<H',d,q+20+2*(c-a))
            else: break
            if g!=0xffff: cm.setdefault(c,g)
        if ty==2:
            n,=struct.unpack_from('<H',d,q+20)
            for i in range(n): c,g=struct.unpack_from('<HH',d,q+22+4*i); cm.setdefault(c,g)
    q+=s
ch=[c for c in list(range(33,127))+list(range(161,256))+[0x2026,0x2022,0x25cb,0x25cf,0x2192,0x2190,0x2713]+list(range(0xe000,0xe010))+([0x2605,0x2606,0x25b2,0x25b3,0x25a1,0x25b6,0x25bc,0x25c0,0x2022,0x2191,0x2193,0xd7]+list(range(0xe040,0xe080)) if a_launcher else []) if c in cm]
CW,CH=cwid+2,chei+2; W=16*CW; R=(len(ch)+15)//16; im=bytearray(b'\xff\xff\xff\0'*(W*R*CH)); cache={}
for i,c in enumerate(ch):
    g=cm[c]; k=cols*rows; si=g//k
    if si not in cache: cache[si]=dec(d[so+si*ssz:so+(si+1)*ssz],sw,sh,fm if fm!=11 else 13) if fm!=11 else dec(d[so+si*ssz:so+(si+1)*ssz],sw,sh,13)
    p=cache[si]; gx,gy=g%k%cols*(cwid+1)+1,g%k//cols*(chei+1)+1; ax,ay=i%16*CW+1,i//16*CH+1
    for y in range(chei):
        for x in range(cwid):
            if gy+y<sh and gx+x<sw: im[((ay+y)*W+ax+x)*4+3]=p[((gy+y)*sw+gx+x)*4+3]
    l,gw,cadv=cw.get(g,(0,cwid,cwid)); L.append(f'G {c} {ax} {ay} {l} {gw} {cadv}')
l,gw,cadv=cw[cm[32]]; L.append(f'G 32 0 0 0 0 {cadv}')
L.append('N font %d'%save('font',W,R*CH,bytes(im)))
(OUT/'screens.txt').write_text('\n'.join(L))
