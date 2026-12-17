#!/usr/bin/env python3
"""Extrai as tabelas normativas do Opus (CELT e SILK) do código-fonte da libopus
(licença BSD de 3 cláusulas, Xiph.Org e outros) para arquivos .inc do PlayerMusica.

uso: gen_opus_tables.py <diretório da libopus> <diretório de saída>
"""
import re, sys, os
root, outdir = sys.argv[1], sys.argv[2]

def arrays(path):
    src = open(os.path.join(root, path)).read()
    src = re.sub(r'/\*.*?\*/', '', src, flags=re.S)
    return src

def grab(path, name, want_float=None, ctype=None, newname=None):
    src = arrays(path)
    for m in re.finditer(r'(?:static\s+)?(?:const\s+)?[\w ]+?\b' + re.escape(name) + r'\s*((?:\[[^\]]*\])+)\s*=\s*\{', src):
        i = m.end(); depth = 1; j = i
        while depth:
            if src[j] == '{': depth += 1
            elif src[j] == '}': depth -= 1
            j += 1
        body = src[i:j - 1]
        if want_float is True and '.' not in body: continue
        if want_float is False and '.' in body: continue
        nums = re.findall(r'-?\d+\.\d*(?:[eE][-+]?\d+)?f?|-?\d+', body)
        return nums, m.group(1)
    raise SystemExit('não achei ' + name + ' em ' + path)

def emit(f, ctype, name, nums, per=12):
    f.write('static const %s %s[%d] = {\n' % (ctype, name, len(nums)))
    for k in range(0, len(nums), per):
        f.write('    ' + ', '.join(n if not n.endswith('f') or '.' in n else n for n in nums[k:k + per]) + ',\n')
    f.write('};\n')

hdr = ('// Gerado por tools/gen_opus_tables.py a partir da libopus 1.5.2\n'
       '// (BSD 3 cláusulas: Copyright 2001-2023 Xiph.Org, Skype Limited, Octasic, Jean-Marc Valin,\n'
       '// Timothy B. Terriberry, CSIRO, Gregory Maxwell, Mark Borgerding, Erik de Castro Lopo,\n'
       '// Mozilla, Amazon). Não editar.\n')

with open(os.path.join(outdir, 'celt_tables.inc'), 'w') as f:
    f.write(hdr)
    for path, name, ctype, fl in [
        ('celt/modes.c', 'eband5ms', 'int16_t', None),
        ('celt/modes.c', 'band_allocation', 'uint8_t', None),
        ('celt/static_modes_float.h', 'logN400', 'int16_t', None),
        ('celt/static_modes_float.h', 'cache_index50', 'int16_t', None),
        ('celt/static_modes_float.h', 'cache_bits50', 'uint8_t', None),
        ('celt/static_modes_float.h', 'cache_caps50', 'uint8_t', None),
        ('celt/static_modes_float.h', 'window120', 'float', True),
        ('celt/quant_bands.c', 'eMeans', 'float', True),
        ('celt/quant_bands.c', 'e_prob_model', 'uint8_t', None),
    ]:
        nums, _ = grab(path, name, fl)
        emit(f, ctype, 'k' + ''.join(w.capitalize() for w in name.split('_')), nums)
print('ok')
