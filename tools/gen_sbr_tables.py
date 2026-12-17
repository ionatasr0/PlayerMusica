#!/usr/bin/env python3
"""Gera app/src/main/cpp/decoders/sbr_tables.inc (tabelas normativas do SBR e do
Parametric Stereo, ISO/IEC 14496-3) a partir das tabelas do FFmpeg 7.1
(libavcodec/aac/aacdec_tab.c, aacsbrdata.h, sbrdsp_template.c, aacpsdata.c;
licença LGPL 2.1 ou posterior). Só os dados numéricos são usados.

Os livros Huffman vêm como pares (símbolo, comprimento) na ordem canônica:
cada entrada recebe o próximo código do seu comprimento (árvore da esquerda para
a direita). Aqui eles viram (código, comprimento, símbolo − deslocamento), já
conferidos pela desigualdade de Kraft (=1, códigos completos).

uso: gen_sbr_tables.py <dir FFmpeg/libavcodec> <saída.inc>
"""
import os, re, sys
from fractions import Fraction

src, out = sys.argv[1], sys.argv[2]

def read(path):
    s = open(os.path.join(src, path)).read()
    return re.sub(r'/\*.*?\*/', '', re.sub(r'//[^\n]*', '', s), flags=re.S)

def body(text, name):
    m = re.search(r'\b' + re.escape(name) + r'\b[^=;{]*=\s*\{', text)
    if not m: raise SystemExit('não achei ' + name)
    i = m.end(); depth = 1; j = i
    while depth:
        if text[j] == '{': depth += 1
        elif text[j] == '}': depth -= 1
        j += 1
    return text[i:j - 1]

def ints(b):
    return [int(x) for x in re.findall(r'-?\d+', b)]

def floats(b):
    return [x for x in re.findall(r'-?\d+\.\d+(?:[eE][-+]?\d+)?', b)]

def canonical(pairs):
    """pares (símbolo, comprimento) → lista (código, comprimento, símbolo)"""
    code, out, kraft = 0, [], Fraction(0)
    for sym, ln in pairs:
        out.append(((code >> (32 - ln)), ln, sym))
        code += 1 << (32 - ln)
        kraft += Fraction(1, 2 ** ln)
    assert kraft == 1, 'livro incompleto'
    return out

tab = read('aac/aacdec_tab.c')
sbr_pairs = ints(body(tab, 'sbr_huffman_tab'))
sbr_sizes = ints(body(tab, 'sbr_huffman_nb_codes'))
sbr_offs = ints(body(tab, 'sbr_vlc_offsets'))
assert len(sbr_pairs) == 2 * sum(sbr_sizes)

ps = read('aacpsdata.c')
ps_pairs = ints(body(ps, 'aacps_huff_tabs'))
ps_sizes = ints(body(ps, 'huff_sizes'))
ps_offs = ints(body(ps, 'huff_offset'))
assert len(ps_pairs) == 2 * sum(ps_sizes)
k20 = ints(body(ps, 'ff_k_to_i_20'))
k34 = ints(body(ps, 'ff_k_to_i_34'))

sbrdata = read('aacsbrdata.h')
window = floats(body(sbrdata, 'sbr_qmf_window_us'))
assert len(window) == 640
offset = ints(body(sbrdata, 'sbr_offset'))
assert len(offset) == 96

noise = floats(body(read('sbrdsp_template.c'), 'ff_sbr_noise_table'))
# o FFmpeg repete as 32 primeiras entradas no fim (para SIMD); a norma tem 512
assert len(noise) == 1088 and noise[1024:] == noise[:64]
noise = noise[:1024]

with open(out, 'w') as f:
    f.write('// Gerado por tools/gen_sbr_tables.py a partir das tabelas do FFmpeg 7.1\n'
            '// (LGPL 2.1 ou posterior; dados normativos da ISO/IEC 14496-3). Não editar.\n\n')

    def books(prefix, pairs, sizes, offs):
        p = 0
        names = []
        for t, (n, off) in enumerate(zip(sizes, offs)):
            ps_ = [(pairs[2 * (p + i)], pairs[2 * (p + i) + 1]) for i in range(n)]
            p += n
            codes = canonical(ps_)
            name = '%s%d' % (prefix, t)
            names.append((name, n))
            f.write('static const HuffCode %s[%d] = {\n' % (name, n))
            for k in range(0, n, 6):
                f.write('    ' + ' '.join('{0x%x, %d, %d},' % (c, l, s + off) for c, l, s in codes[k:k + 6]) + '\n')
            f.write('};\n')
        f.write('static const HuffBook %sBooks[%d] = {%s};\n\n' % (
            prefix, len(names), ', '.join('{%s, %d}' % nm for nm in names)))

    # SBR: 0 t_env_1.5 1 f_env_1.5 2 t_env_bal_1.5 3 f_env_bal_1.5 4 t_env_3 5 f_env_3
    #      6 t_env_bal_3 7 f_env_bal_3 8 t_noise_3 9 t_noise_bal_3
    books('kSbrHuff', sbr_pairs, sbr_sizes, sbr_offs)
    # PS: 0 iid_df1 1 iid_dt1 2 iid_df0 3 iid_dt0 4 icc_df 5 icc_dt 6 ipd_df 7 ipd_dt 8 opd_df 9 opd_dt
    books('kPsHuff', ps_pairs, ps_sizes, ps_offs)

    f.write('static const float kSbrQmfWindow[640] = {\n')
    for k in range(0, 640, 6):
        f.write('    ' + ', '.join(w + 'f' for w in window[k:k + 6]) + ',\n')
    f.write('};\n\n')
    f.write('static const float kSbrNoise[512][2] = {\n')
    for k in range(0, 1024, 8):
        f.write('    ' + ' '.join('{%sf, %sf},' % (noise[i], noise[i + 1]) for i in range(k, k + 8, 2)) + '\n')
    f.write('};\n\n')
    f.write('static const int8_t kSbrOffset[6][16] = {\n')
    for r in range(6):
        f.write('    {' + ', '.join(str(v) for v in offset[16 * r:16 * r + 16]) + '},\n')
    f.write('};\n\n')
    for name, v in (('kPsKToI20', k20), ('kPsKToI34', k34)):
        f.write('static const int8_t %s[%d] = {%s};\n' % (name, len(v), ', '.join(map(str, v))))
print('ok')
