# Gera fluxos HE-AAC sintéticos: troca o FIL/SBR de cada quadro ADTS por dados SBR (e PS)
# aleatórios mas válidos, mantendo o núcleo AAC. Uso: sbrgen.py in.aac out.aac seed [ps]
# Precisa do binário filpos (app/src/main/cpp/test/filpos.cpp); caminho via FILPOS.
import sys, random, re, math
import numpy as np
import os
FILPOS=os.environ.get('FILPOS', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'filpos'))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, sys.argv[0].rsplit('/',1)[0])
from sbrgen_find import frames, bits, find_fil

inc=open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'app/src/main/cpp/decoders/sbr_tables.inc')).read()
def books(prefix):
    out=[]
    for i in range(10):
        m=re.search(r'%s%d\[\d+\] = \{(.*?)\n\};'%(prefix,i), inc, re.S)
        codes={}
        for c,l,s in re.findall(r'\{0x([0-9a-f]+), (\d+), (-?\d+)\}', m.group(1)):
            codes[int(s)]=format(int(c,16),'0%db'%int(l))
        out.append(codes)
    return out
SBR=books('kSbrHuff'); PS=books('kPsHuff')
OFFS=[[-8,-7,-6,-5,-4,-3,-2,-1,0,1,2,3,4,5,6,7],[-5,-4,-3,-2,-1,0,1,2,3,4,5,6,7,9,11,13],[-5,-3,-2,-1,0,1,2,3,4,5,6,7,9,11,13,16],
      [-6,-4,-2,-1,0,1,2,3,4,5,6,7,9,11,13,16],[-4,-2,-1,0,1,2,3,4,5,6,7,9,11,13,16,20],[-2,-1,0,1,2,3,4,5,6,7,9,11,13,16,20,24]]
F=np.float32
def make_bands(start, stop, num):
    base=np.power(F(stop)/F(start), F(1.0)/F(num)); prod=F(start); prev=start; b=[]
    for k in range(num-1):
        prod=F(prod*base); pres=int(np.rint(prod)); b.append(pres-prev); prev=pres
    b.append(stop-prev); return b
def tables(rate, h):
    start,stop,xover,fs,alt,nb=h['start'],h['stop'],h['xover'],h['fs'],h['alt'],h['nb']
    row={16000:0,22050:1,24000:2,32000:3,44100:4,48000:4,64000:4}[rate]
    t=3000 if rate<32000 else 4000 if rate<64000 else 5000
    smin=((t<<7)+(rate>>1))//rate; tmin=((t<<8)+(rate>>1))//rate
    k0=smin+OFFS[row][start]
    if stop<14: k2=tmin+sum(sorted(make_bands(tmin,64,13))[:stop])
    elif stop==14: k2=2*k0
    else: k2=3*k0
    k2=min(64,k2)
    if k2-k0 > (48 if rate<=32000 else 35 if rate==44100 else 32): return None
    if fs==0:
        dk=alt+1; nm=((k2-k0+(dk&2))>>dk)<<1
        if nm<=0 or xover>=nm: return None
        fm=[k0]+[dk]*nm; d=k2-k0-nm*dk
        if d<0: fm[1]-=1; fm[2]-= (d< -1)
        elif d: fm[nm]+=1
        for k in range(1,nm+1): fm[k]+=fm[k-1]
    else:
        hb=7-fs; two=49*k2>110*k0; k1=2*k0 if two else k2
        n0=int(np.rint(F(hb)*np.log2(F(k1)/F(k0))))*2
        if n0<=0: return None
        v0=sorted(make_bands(k0,k1,n0)); vd0=v0[-1]; fm=[k0]
        for x in v0:
            if x<=0: return None
            fm.append(fm[-1]+x)
        if two:
            iw=F(0.76923076923076923077) if alt else F(1)
            n1=int(np.rint(F(hb)*iw*np.log2(F(k2)/F(k1))))*2
            if n1<=0: return None
            v1=make_bands(k1,k2,n1)
            if min(v1)<vd0:
                v1=sorted(v1); ch=min(vd0-v1[0],(v1[-1]-v1[0])>>1); v1[0]+=ch; v1[-1]-=ch
            v1=sorted(v1)
            for x in v1:
                if x<=0: return None
                fm.append(fm[-1]+x)
        nm=len(fm)-1
        if xover>=nm: return None
    n1=nm-xover; n0=(n1+1)>>1; fh=fm[xover:]; kx=fh[0]; m=fh[-1]-fh[0]
    if kx+m>64 or kx>32 or m<=0: return None
    nq=max(1,int(np.rint(F(nb)*np.log2(F(k2)/F(kx)))))
    if nq>5: return None
    return dict(n=[n0,n1],nq=nq,kx=kx,m=m)


class W:
    def __init__(s): s.b=[]
    def put(s,v,n):
        if n: assert 0<=v<(1<<n),(v,n); s.b.append(format(v,'0%db'%n))
    def code(s,c): s.b.append(c)
    def s(s): return ''.join(s.b)

R=random.Random(int(sys.argv[3])); usePS=len(sys.argv)>4
rate=48000
CL2=[0,1,2,2,3,3]

def choose_header(base):
    for _ in range(500):
        h=dict(base)
        if R.random()<0.6:
            h.update(start=R.randrange(16), stop=R.randrange(16), xover=R.randrange(3), fs=R.randrange(4), alt=R.randrange(2), nb=R.randrange(4))
        h.update(amp=R.randrange(2), lb=R.randrange(4), lg=R.randrange(4), ip=R.randrange(2), sm=R.randrange(2))
        t=tables(rate,h)
        if t: return h,t
    raise SystemExit('no header')
def write_header(w,h):
    w.put(h['amp'],1); w.put(h['start'],4); w.put(h['stop'],4); w.put(h['xover'],3); w.put(0,2)
    w.put(1,1); w.put(1,1)
    w.put(h['fs'],2); w.put(h['alt'],1); w.put(h['nb'],2)
    w.put(h['lb'],2); w.put(h['lg'],2); w.put(h['ip'],1); w.put(h['sm'],1)

class Ch:
    def __init__(s):
        s.envQ=[[0]*48 for _ in range(7)]; s.noiseQ=[[0]*5 for _ in range(3)]
        s.ne=0; s.fr=[0]*7; s.trail=16

def gen_grid(prev_trail=16):
    lead=prev_trail-16
    while True:
        w=W(); cls=R.randrange(4)
        if lead>0 and cls in (0,1): continue
        w.put(cls,2)
        if cls==0:
            e=R.choice([0,1,2]); w.put(e,2); ne=1<<e; f=R.randrange(2); w.put(f,1); fr=[f]*ne; ok=True
        elif cls in (1,2):
            a=R.randrange(4) if cls==1 else lead; nr=R.randrange(4); w.put(a,2); w.put(nr,2); ne=nr+1
            rel=[R.randrange(4) for _ in range(nr)]
            for r in rel: w.put(r,2)
            if cls==1:
                t=[0]*(ne+1); t[ne]=16+a
                for i,r in enumerate(rel): t[ne-1-i]=t[ne-i]-2*r-2
            else:
                t=[a]
                for r in rel: t.append(t[-1]+2*r+2)
                t.append(16)
            ok = t[0]>=0 and all(t[i]<t[i+1] for i in range(ne))
            w.put(R.randrange(min(ne+2,1<<CL2[ne])),CL2[ne])
            fr=[R.randrange(2) for _ in range(ne)]
            for f in fr: w.put(f,1)
            if cls==1: fr=fr[::-1]
        else:
            a=lead; b=R.randrange(4); nl=R.randrange(3); nt=R.randrange(3)
            for v in (a,b,nl,nt): w.put(v,2)
            ne=nl+nt+1; t=[0]*(ne+1); t[0]=a; t[ne]=16+b
            for i in range(nl): r=R.randrange(4); w.put(r,2); t[i+1]=t[i]+2*r+2
            for i in range(nt): r=R.randrange(4); w.put(r,2); t[ne-1-i]=t[ne-i]-2*r-2
            ok = all(t[i]<t[i+1] for i in range(ne))
            w.put(R.randrange(min(ne+2,1<<CL2[ne])),CL2[ne])
            fr=[R.randrange(2) for _ in range(ne)]
            for f in fr: w.put(f,1)
        trail = 16 if cls in (0,2) else t[-1]
        if ok: return dict(bits=w.s(), ne=ne, fr=fr, nn=2 if ne>1 else 1, trail=trail)

def gen_env(c, g, T, amp, bal):
    """devolve (flags dt, bits do envelope) e atualiza c.envQ como o decodificador"""
    delta=2 if bal else 1; odd=T['n'][1]&1
    if bal: nbits=5 if amp else 6; tb,fb=(6,7) if amp else (2,3); lo,hi=0,(12 if amp else 24)
    else: nbits=6 if amp else 7; tb,fb=(4,5) if amp else (0,1); lo,hi=(15,35) if amp else (30,70)
    frs=[c.fr[0]]+g['fr']; dts=[]; w=W()
    for i in range(g['ne']):
        res=frs[i+1]; nb=T['n'][res]; prev=c.envQ[i]; cur=c.envQ[i+1]
        dt=R.random()<0.5; dts.append(int(dt))
        if dt:
            for j in range(nb):
                k = j if res==frs[i] else ((j+odd)>>1) if res else (2*j-odd if j else 0)
                d=R.randint(-2,2)
                if not (lo<=prev[k]+delta*d<=hi): d=0 if lo<=prev[k]<=hi else (1 if prev[k]<lo else -1)
                while not (0<=prev[k]+delta*d<=127): d+= 1 if prev[k]+delta*d<0 else -1
                cur[j]=prev[k]+delta*d; w.code(SBR[tb][d])
        else:
            v0=R.randint(lo,hi)//delta; cur[0]=v0*delta; w.put(v0,nbits)
            for j in range(1,nb):
                d=R.randint(-3,3)
                if not (lo<=cur[j-1]+delta*d<=hi): d=-d
                if not (0<=cur[j-1]+delta*d<=127): d=0
                cur[j]=cur[j-1]+delta*d; w.code(SBR[fb][d])
    c.envQ[0]=list(c.envQ[g['ne']])
    return dts, w.s()

def gen_noise(c, g, T, bal):
    delta=2 if bal else 1; tb,fb=(9,7) if bal else (8,5); hi=24 if bal else 30
    dts=[]; w=W()
    for i in range(g['nn']):
        prev=c.noiseQ[i]; cur=c.noiseQ[i+1]; dt=R.random()<0.5; dts.append(int(dt))
        if dt:
            for j in range(T['nq']):
                d=R.randint(-2,2)
                if not (0<=prev[j]+delta*d<=hi): d=-d
                if not (0<=prev[j]+delta*d<=30): d=0
                cur[j]=prev[j]+delta*d; w.code(SBR[tb][d])
        else:
            v0=R.randint(0,hi)//delta; cur[0]=v0*delta; w.put(v0,5)
            for j in range(1,T['nq']):
                d=R.randint(-3,3)
                if not (0<=cur[j-1]+delta*d<=hi): d=-d
                if not (0<=cur[j-1]+delta*d<=30): d=0
                cur[j]=cur[j-1]+delta*d; w.code(SBR[fb][d])
    c.noiseQ[0]=list(c.noiseQ[g['nn']])
    return dts, w.s()

class PsState:
    def __init__(s):
        s.iid=[[0]*34 for _ in range(5)]; s.icc=[[0]*34 for _ in range(5)]
        s.ipd=[[0]*34 for _ in range(5)]; s.opd=[[0]*34 for _ in range(5)]
        s.ne=0; s.hdr=None
NRP=[10,20,34,10,20,34]; NRI=[5,11,17,5,11,17]
def gen_ps(p, first):
    w=W(); header = first or R.random()<0.15
    w.put(int(header),1)
    if header:
        h=dict(iid=R.randrange(2) or first, im=R.randrange(6), icc=R.randrange(2) or first, cm=R.randrange(6), ext=R.randrange(2))
        w.put(int(h['iid']),1)
        if h['iid']: w.put(h['im'],3)
        w.put(int(h['icc']),1)
        if h['icc']: w.put(h['cm'],3)
        w.put(h['ext'],1)
        old=p.hdr or {}
        # campos não enviados mantêm o valor anterior no decodificador
        if not h['iid']: h['im']=old.get('im',0)
        if not h['icc']: h['cm']=old.get('cm',0)
        p.hdr=h
    h=p.hdr
    nrI=NRP[h['im']]; q=1 if h['im']>2 else 0; nrC=NRP[h['cm']]; nrO=NRI[h['im']]
    fc=R.randrange(2); w.put(fc,1); idx=R.randrange(4); w.put(idx,2)
    ne=[[0,1,2,4],[1,2,3,4]][fc][idx]; old_ne=p.ne
    if fc:
        b=sorted(R.randrange(32) for _ in range(ne))
        for x in b: w.put(x,5)
        border_last=b[-1] if ne else -1
    else:
        border_last=31 if ne else -1
    lim=7+8*q
    def par(rows, num, bdf, bdt, e, lo, hi, mask):
        dt=R.random()<0.5; ww=W(); ww.put(int(dt),1)
        if dt:
            ep=max(e-1 if e else old_ne-1,0)
            for b in range(num):
                if mask: d=R.randint(0,7); v=(rows[ep][b]+d)&mask
                else:
                    v=min(hi,max(lo,rows[ep][b]+R.randint(-2,2))); d=v-rows[ep][b]
                rows[e][b]=v; ww.code(PS[bdt][d])
        else:
            v=0
            for b in range(num):
                tgt=R.randint(lo,hi); d=tgt-v
                if mask: d=R.randint(-3,4) if False else R.randint(0,7); v=(v+d)&mask
                else: v=tgt
                rows[e][b]=v; ww.code(PS[bdf][d])
        return ww.s()
    for e in range(ne):
        if h['iid']: w.code(par(p.iid, nrI, 0 if q else 2, 1 if q else 3, e, -lim, lim, 0))
    if not h['iid']: p.iid=[[0]*34 for _ in range(5)]
    for e in range(ne):
        if h['icc']: w.code(par(p.icc, nrC, 4, 5, e, 0, 7, 0))
    if not h['icc']: p.icc=[[0]*34 for _ in range(5)]
    ipdopd=0
    if h['ext']:
        x=W(); ipdopd=R.randrange(2); x.put(0,2); x.put(ipdopd,1)
        if ipdopd:
            for e in range(ne):
                x.code(par(p.ipd, nrO, 6, 7, e, 0, 7, 7)); x.code(par(p.opd, nrO, 8, 9, e, 0, 7, 7))
        x.put(0,1)
        body=x.s(); nbytes=(len(body)+7)//8
        if nbytes>=15: w.put(15,4); w.put(nbytes-15,8)
        else: w.put(nbytes,4)
        w.code(body+'0'*(nbytes*8-len(body)))
    p.enable_ipdopd = ipdopd if h['ext'] else getattr(p,'enable_ipdopd',0)
    if not ne or border_last<31:
        src=ne-1 if ne else old_ne-1
        if src>=0 and src!=ne:
            if h['iid']: p.iid[ne]=list(p.iid[src])
            if h['icc']: p.icc[ne]=list(p.icc[src])
            if p.enable_ipdopd: p.ipd[ne]=list(p.ipd[src]); p.opd[ne]=list(p.opd[src])
        ne+=1
    if not p.enable_ipdopd: p.ipd=[[0]*34 for _ in range(5)]; p.opd=[[0]*34 for _ in range(5)]
    p.ne=ne
    return w.s()

def main():
    import subprocess
    pos=[int(x) for x in subprocess.check_output([FILPOS,sys.argv[1]]).split()]
    fr=frames(sys.argv[1]); out=bytearray()
    base=None; chs=[Ch(),Ch()]; ps=PsState(); h=T=None; nframes=0
    import copy
    fi=0
    while fi < len(fr):
        hd,body=fr[fi]
        snap=copy.deepcopy((chs,ps,h,T,base))
        B=bits(body); c=[x for x in find_fil(B) if x[0]==pos[fi]]; p,q,cnt=c[0]
        cpe = B[0:3]=='001'
        if base is None:
            s=B[q+4:]; assert s[0]=='1'
            base=dict(amp=int(s[1]),start=int(s[2:6],2),stop=int(s[6:10],2),xover=int(s[10:13],2),fs=2,alt=1,nb=2)
        w=W(); w.put(13,4)
        hdr = fi==0 or R.random()<0.08
        w.put(int(hdr),1)
        if hdr:
            h,T=choose_header(base if fi==0 else h); write_header(w,h)
        if cpe:
            w.put(0,1); coup=R.randrange(2) if chs[0].trail==chs[1].trail else 0; w.put(coup,1)
            if coup:
                g=gen_grid(chs[0].trail); w.code(g['bits'])
                for c_ in chs: c_.fr[0]=c_.fr[c_.ne]; c_.trail=g['trail']
                amp = 0 if (g['bits'][:2]=='00' and g['ne']==1) else h['amp']
                d0,e0=gen_env(chs[0],g,T,amp,False); n0,z0=gen_noise(chs[0],g,T,False)
                d1,e1=gen_env(chs[1],g,T,amp,True); n1,z1=gen_noise(chs[1],g,T,True)
                for d in d0: w.put(d,1)
                for d in n0: w.put(d,1)
                for d in d1: w.put(d,1)
                for d in n1: w.put(d,1)
                for _ in range(T['nq']): w.put(R.randrange(4),2)
                w.code(e0); w.code(z0); w.code(e1); w.code(z1)
                for c_ in chs: c_.fr[1:g['ne']+1]=g['fr']; c_.ne=g['ne']
            else:
                gs=[gen_grid(chs[0].trail),gen_grid(chs[1].trail)]; w.code(gs[0]['bits']); w.code(gs[1]['bits'])
                chs[0].trail=gs[0]['trail']; chs[1].trail=gs[1]['trail']
                res=[]
                for c_,g in zip(chs,gs):
                    c_.fr[0]=c_.fr[c_.ne]
                    amp = 0 if (g['bits'][:2]=='00' and g['ne']==1) else h['amp']
                    res.append((gen_env(c_,g,T,amp,False),gen_noise(c_,g,T,False)))
                for (d,_),(n,_) in res:
                    for x in d: w.put(x,1)
                    for x in n: w.put(x,1)
                for _ in range(2*T['nq']): w.put(R.randrange(4),2)
                w.code(res[0][0][1]); w.code(res[1][0][1]); w.code(res[0][1][1]); w.code(res[1][1][1])
                for c_,g in zip(chs,gs): c_.fr[1:g['ne']+1]=g['fr']; c_.ne=g['ne']
            for _ in range(2):
                f=R.randrange(2); w.put(f,1)
                for _ in range(T['n'][1] if f else 0): w.put(R.randrange(2),1)
            w.put(0,1)
        else:
            w.put(0,1); g=gen_grid(chs[0].trail); w.code(g['bits'])
            c_=chs[0]; c_.fr[0]=c_.fr[c_.ne]; c_.trail=g['trail']
            amp = 0 if (g['bits'][:2]=='00' and g['ne']==1) else h['amp']
            (d,e),(n,z)=gen_env(c_,g,T,amp,False),gen_noise(c_,g,T,False)
            for x in d: w.put(x,1)
            for x in n: w.put(x,1)
            for _ in range(T['nq']): w.put(R.randrange(4),2)
            w.code(e); w.code(z)
            c_.fr[1:g['ne']+1]=g['fr']; c_.ne=g['ne']
            f=R.randrange(2); w.put(f,1)
            for _ in range(T['n'][1] if f else 0): w.put(R.randrange(2),1)
            if usePS:
                w.put(1,1); pb='10'+gen_ps(ps, fi==0)   # id 2 + ps_data
                nbytes=(len(pb)+7)//8
                if nbytes>=15: w.put(15,4); w.put(nbytes-15,8)
                else: w.put(nbytes,4)
                w.code(pb+'0'*(nbytes*8-len(pb)))
            else: w.put(0,1)
        payload=w.s(); nb=(len(payload)+7)//8; payload+='0'*(nb*8-len(payload))
        if nb>269:
            chs,ps,h,T,base=snap; continue
        fil='110'+(format(nb,'04b') if nb<15 else '1111'+format(nb-14,'08b'))+payload
        nbits=B[:p]+fil+'111'; nbits+='0'*((-len(nbits))%8)
        nbody=int(nbits,2).to_bytes(len(nbits)//8,'big')
        L=len(hd)+len(nbody); hd=bytearray(hd)
        hd[3]=(hd[3]&0xFC)|((L>>11)&3); hd[4]=(L>>3)&0xFF; hd[5]=(hd[5]&0x1F)|((L&7)<<5)
        out+=hd+nbody
        fi+=1
    open(sys.argv[2],'wb').write(out)
main()
