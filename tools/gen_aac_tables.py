#!/usr/bin/env python3
"""Gera app/src/main/cpp/decoders/aac_tables.inc a partir do aac_rom.c do
VisualOn AAC encoder (Apache-2.0, https://github.com/mstorsjo/vo-aacenc).

As tabelas do codificador trazem, para cada símbolo, o código Huffman (ctab) e o
comprimento (ltab, às vezes dois livros empacotados num UWord16). Aqui elas viram
listas (código, comprimento) na ordem de índice da norma, já conferidas pela
desigualdade de Kraft (=1 em cada livro, ou seja, códigos completos).

uso: gen_aac_tables.py aac_rom.c saida.inc
"""
import re, sys
from fractions import Fraction

src = open(sys.argv[1]).read()

def table(name):
    m = re.search(r'\b' + name + r'\s*(\[[^=]*)=\s*\{', src)
    i = m.end(); depth = 1; j = i
    while depth:
        if src[j] == '{': depth += 1
        elif src[j] == '}': depth -= 1
        j += 1
    body = src[i:j-1]
    body = re.sub(r'/\*.*?\*/', '', body, flags=re.S)
    return [int(x, 0) for x in re.findall(r'0x[0-9a-fA-F]+|\d+', body)]

books = {}
pairs = {1: ('huff_ltab1_2', 1), 2: ('huff_ltab1_2', 0), 3: ('huff_ltab3_4', 1), 4: ('huff_ltab3_4', 0),
         5: ('huff_ltab5_6', 1), 6: ('huff_ltab5_6', 0), 7: ('huff_ltab7_8', 1), 8: ('huff_ltab7_8', 0),
         9: ('huff_ltab9_10', 1), 10: ('huff_ltab9_10', 0)}
for cb in range(1, 12):
    codes = table('huff_ctab%d' % cb)
    if cb == 11:
        lens = table('huff_ltab11')
    else:
        name, hi = pairs[cb]
        packed = table(name)
        lens = [(v >> 8) if hi else (v & 0xff) for v in packed]
    assert len(codes) == len(lens), cb
    books[cb] = list(zip(codes, lens))
books[0] = list(zip(table('huff_ctabscf'), table('huff_ltabscf')))

expect = {0: 121, 1: 81, 2: 81, 3: 81, 4: 81, 5: 81, 6: 81, 7: 64, 8: 64, 9: 169, 10: 169, 11: 289}
for cb, b in books.items():
    assert len(b) == expect[cb], (cb, len(b))
    k = sum(Fraction(1, 2 ** l) for c, l in b)
    assert k == 1, ('Kraft', cb, k)
    seen = set()
    for c, l in b:
        assert c < (1 << l)
        seen.add((c, l))
    assert len(seen) == len(b)
    # prefixo livre
    s = sorted(b, key=lambda x: x[1])
    pre = set()
    for c, l in s:
        for pl in range(1, l):
            assert (c >> (l - pl), pl) not in pre, ('prefixo', cb)
        pre.add((c, l))

sfb_long = table('sfBandTabLong'); sfb_long_off = table('sfBandTabLongOffset')
sfb_short = table('sfBandTabShort'); sfb_short_off = table('sfBandTabShortOffset')
tot_long = table('sfBandTotalLong'); tot_short = table('sfBandTotalShort')

out = open(sys.argv[2], 'w')
out.write('// Gerado por tools/gen_aac_tables.py a partir do aac_rom.c do VisualOn AAC\n'
          '// encoder (Apache License 2.0, Copyright 2003-2010 VisualOn). Não editar.\n'
          '// {código, comprimento} na ordem de índice da ISO/IEC 14496-3; livro 0 = fatores de escala.\n')
for cb in range(12):
    b = books[cb]
    out.write('static const uint32_t kAacHcb%d[%d][2] = {\n' % (cb, len(b)))
    for i in range(0, len(b), 6):
        out.write('    ' + ' '.join('{0x%x, %d},' % e for e in b[i:i+6]) + '\n')
    out.write('};\n')
out.write('static const uint32_t (*const kAacHcb[12])[2] = {' + ', '.join('kAacHcb%d' % i for i in range(12)) + '};\n')
out.write('static const int kAacHcbSize[12] = {' + ', '.join(str(len(books[i])) for i in range(12)) + '};\n')
# offsets: índice de taxa 0..11 → (bandas, tabela). Cada lista inclui o 1024/128 final.
def emit(name, tab, offs, tots, end):
    out.write('static const int16_t %s[12][%d] = {\n' % (name, max(tots) + 1))
    for i in range(12):
        o = offs[i]; n = tots[i]
        row = tab[o:o + n + 1]
        assert row[0] == 0 and row[-1] == end, (name, i, row)
        out.write('    {' + ', '.join(map(str, row)) + '},\n')
    out.write('};\n')
    out.write('static const uint8_t %sCount[12] = {%s};\n' % (name, ', '.join(map(str, tots))))
emit('kAacSwbLong', sfb_long, sfb_long_off, tot_long, 1024)
emit('kAacSwbShort', sfb_short, sfb_short_off, tot_short, 128)
print('ok')
