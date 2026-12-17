import sys
def frames(path):
    d=open(path,'rb').read(); p=0; out=[]
    while p+7<=len(d):
        a=d[p:p+7]
        assert a[0]==0xFF and (a[1]&0xF6)==0xF0, p
        prot=not(a[1]&1); ln=((a[3]&3)<<11)|(a[4]<<3)|(a[5]>>5); hdr=7+(2 if prot else 0)
        out.append((d[p:p+hdr], d[p+hdr:p+ln])); p+=ln
    return out
def bits(b): return ''.join(f'{x:08b}' for x in b)
def tail_ok(B,pos):
    for _ in range(8):
        t=B[pos:pos+3]
        if t=='111': return len(B)-(pos+3)<8
        if t!='110': return False
        cnt=int(B[pos+3:pos+7],2); pos+=7
        if cnt==15: cnt+=int(B[pos:pos+8],2)-1; pos+=8
        pos+=8*cnt
    return False
def find_fil(B):
    c=[]
    for p in range(len(B)-14, 0, -1):
        if B[p:p+3]!='110': continue
        cnt=int(B[p+3:p+7],2); q=p+7
        if cnt==15: cnt+=int(B[q:q+8],2)-1; q+=8
        if q+4>len(B): continue
        ext=int(B[q:q+4],2)
        if ext not in (13,14): continue
        end=q+8*cnt
        if tail_ok(B,end): c.append((p,q,cnt))
    return c
if __name__=='__main__':
    fr=frames(sys.argv[1]); amb=0; none=0
    for h,b in fr:
        c=find_fil(bits(b))
        if not c: none+=1
        elif len(c)>1: amb+=1
    print(len(fr),'frames; none',none,'ambiguous',amb, 'prot', len(fr[0][0]))
    B=bits(fr[0][1]); p,q,cnt=find_fil(B)[0]; s=B[q+4:]
    print('first FIL at',p,'cnt',cnt,'payload head',s[:40])
