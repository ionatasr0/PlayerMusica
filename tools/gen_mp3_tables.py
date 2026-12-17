import re, sys
src = open(sys.argv[1]).read()
# huffman tree array
m = re.search(r'g_huffman_table\[\]\s*=\s*\{(.*?)\n\};', src, re.S)
body = re.sub(r'//[^\n]*', '', m.group(1))
tree = [int(x,16) for x in re.findall(r'0x[0-9a-fA-F]+', body)]
starts = {1:(0,7),2:(7,17),3:(24,17),5:(41,31),6:(72,31),7:(103,71),8:(174,71),9:(245,71),
          10:(316,127),11:(443,127),12:(570,127),13:(697,511),15:(1208,511),16:(1719,511),24:(2230,512),
          32:(2742,31),33:(2773,31)}
def walk(off, n):
    t = tree[off:off+n]
    res = {}
    def rec(p, code, ln):
        if p >= n: raise Exception('overflow')
        if (t[p] & 0xff00) == 0:
            res[t[p] & 0xff] = (code, ln); return
        # left (bit 0)
        q = p
        while (t[q] >> 8) >= 250: q += t[q] >> 8
        rec(q + (t[q] >> 8), code << 1, ln + 1)
        q = p
        while (t[q] & 0xff) >= 250: q += t[q] & 0xff
        rec(q + (t[q] & 0xff), (code << 1) | 1, ln + 1)
    rec(0, 0, 0)
    return res
out = []
out.append('// Huffman codebooks of ISO/IEC 11172-3 Annex B (Table B.7), standard data.')
out.append('// Converted to (code,len) form by tools/gen_tables.py from the public-domain (Unlicense)')
out.append('// tree tables of PDMP3. Index = x*16+y for pair tables, value for quad tables.')
for k,(o,n) in starts.items():
    r = walk(o, n)
    size = 16 if k >= 32 else 256
    if k == 33:
        r2 = {v:(15-v,4) for v in range(16)}
        if r != r2: print('table33 mismatch', r, file=sys.stderr)
    codes = []; lens = []
    for i in range(size):
        if k < 32:
            key = ((i//16) << 4) | (i % 16)
        else: key = i
        c,l = r.get(key, (0,0))
        codes.append(c); lens.append(l)
    # kraft check
    kr = sum(2.0**-l for l in lens if l)
    if abs(kr-1.0) > 1e-9: print('kraft', k, kr, file=sys.stderr)
    out.append(f'static const uint16_t kHuffCode{k}[{size}] = {{' + ','.join(str(c) for c in codes) + '};')
    out.append(f'static const uint8_t kHuffLen{k}[{size}] = {{' + ','.join(str(l) for l in lens) + '};')
# synth window
m = re.search(r'g_synth_dtbl\[512\]\s*=\s*\{(.*?)\};', src, re.S)
d = [float(x) for x in re.findall(r'-?\d+\.\d+', m.group(1))]
assert len(d) == 512, len(d)
out.append('// Synthesis window D[i] of ISO/IEC 11172-3 Table B.3 (standard data, from PDMP3, public domain).')
out.append('static const float kSynthWindow[512] = {' + ','.join(repr(x)+'f' for x in d) + '};')
open(sys.argv[2],'w').write('\n'.join(out)+'\n')
print('ok')
