#!/usr/bin/env python3
"""Gera app/src/main/cpp/decoders/wma_tables.inc a partir das tabelas do FFmpeg
(libavcodec/wmadata.h e wma_freqs.c, licença LGPL 2.1 ou posterior).
uso: gen_wma_tables.py <dir FFmpeg/libavcodec> <saída>"""
import re, sys, os
src, out = sys.argv[1], sys.argv[2]
text = ''
for f in ('wmadata.h', 'wma_freqs.c'):
    s = open(os.path.join(src, f)).read()
    text += re.sub(r'/\*.*?\*/', '', s, flags=re.S) + '\n'

def arr(name):
    m = re.search(r'\b' + name + r'\s*(\[[^\]]*\]\s*)+=\s*\{(.*?)\}\s*;', text, flags=re.S)
    if not m: sys.exit('faltou ' + name)
    body = m.group(2).replace('{', ' ').replace('}', ' ')
    return [v.strip() for v in body.split(',') if v.strip()]

o = ['// Gerado por tools/gen_wma_tables.py — NÃO EDITAR.',
     '// Tabelas do Windows Media Audio v1/v2 extraídas do FFmpeg (libavcodec/wmadata.h,',
     '// Copyright (c) 2002 The FFmpeg Project), sob a LGPL 2.1 ou posterior.',
     '#pragma once', '#include <cstdint>', '']
def emit(typ, cname, vals):
    o.append(f'static const {typ} {cname}[{len(vals)}] = {{')
    for i in range(0, len(vals), 16): o.append('    ' + ', '.join(vals[i:i + 16]) + ',')
    o.append('};')
def rows(name):
    m = re.search(r'\b' + name + r'\s*(\[[^\]]*\]\s*)+=\s*\{(.*)\}\s*;', text.split(name, 1)[0][-0:] + name + text.split(name, 1)[1].split('};', 1)[0] + '};', flags=re.S)
    rs = re.findall(r'\{([^{}]*)\}', m.group(2))
    out = []
    for r in rs:
        v = [x.strip() for x in r.split(',') if x.strip()]
        out += v + ['0'] * (25 - len(v))
    return out + ['0'] * (75 - len(out))
for r in ('22050', '32000', '44100'):
    emit('uint8_t', 'kExpBand' + r, rows('exponent_band_' + r))  # [3][25], 1º valor = nº de bandas
emit('uint16_t', 'kCriticalFreqs', arr('ff_wma_critical_freqs'))
# hgain: pares (símbolo, comprimento) com códigos atribuídos em ordem (como vlc_init_from_lengths)
hv = [int(v) for v in arr('ff_wma_hgain_hufftab')]
codes, acc = [], 0
for i in range(0, len(hv), 2):
    sym, ln = hv[i], hv[i + 1]
    codes += [str(acc >> (32 - ln)), str(ln), str(sym - 18)]
    acc += 1 << (32 - ln)
emit('int32_t', 'kHgainCodes', codes)   # code, len, sym
lsp = [v.rstrip('f').rstrip('F') + 'f' if '.' in v or 'e' in v else v for v in arr('ff_wma_lsp_codebook')]
emit('float', 'kLspCodebook', lsp)
for i in range(6):
    emit('uint32_t', f'kCoef{i}Codes', arr(f'coef{i}_huffcodes'))
    emit('uint8_t', f'kCoef{i}Bits', arr(f'coef{i}_huffbits'))
    emit('uint16_t', f'kLevels{i}', arr(f'levels{i}'))
open(out, 'w').write('\n'.join(o) + '\n')
print('ok')
