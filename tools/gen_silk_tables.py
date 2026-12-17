#!/usr/bin/env python3
"""Gera app/src/main/cpp/decoders/opus/silk_tables.inc a partir das tabelas da
implementação de referência do Opus (libopus, licença BSD de 3 cláusulas).
uso: gen_silk_tables.py <dir libopus/silk> <saída>"""
import re, sys, os

src, out = sys.argv[1], sys.argv[2]
files = ['tables_other.c', 'tables_gain.c', 'tables_pitch_lag.c', 'tables_pulses_per_block.c', 'tables_LTP.c',
         'tables_NLSF_CB_NB_MB.c', 'tables_NLSF_CB_WB.c', 'pitch_est_tables.c', 'table_LSF_cos.c', 'resampler_rom.c', 'resampler_rom.h']
text = ''
for f in files:
    s = open(os.path.join(src, f)).read()
    s = re.sub(r'/\*.*?\*/', '', s, flags=re.S)
    text += s + '\n'

def fix(m):
    c, q = float(m.group(1)), int(m.group(2))
    return str(int(c * (1 << q) + (0.5 if c >= 0 else -0.5)))

want = [
    ('uint8_t', 'silk_stereo_pred_joint_iCDF'), ('int16_t', 'silk_stereo_pred_quant_Q13'),
    ('uint8_t', 'silk_stereo_only_code_mid_iCDF'), ('uint8_t', 'silk_LBRR_flags_2_iCDF'), ('uint8_t', 'silk_LBRR_flags_3_iCDF'),
    ('uint8_t', 'silk_lsb_iCDF'), ('uint8_t', 'silk_LTPscale_iCDF'), ('uint8_t', 'silk_type_offset_VAD_iCDF'),
    ('uint8_t', 'silk_type_offset_no_VAD_iCDF'), ('uint8_t', 'silk_NLSF_interpolation_factor_iCDF'),
    ('int16_t', 'silk_Quantization_Offsets_Q10'), ('int16_t', 'silk_LTPScales_table_Q14'),
    ('uint8_t', 'silk_uniform3_iCDF'), ('uint8_t', 'silk_uniform4_iCDF'), ('uint8_t', 'silk_uniform5_iCDF'),
    ('uint8_t', 'silk_uniform6_iCDF'), ('uint8_t', 'silk_uniform8_iCDF'), ('uint8_t', 'silk_NLSF_EXT_iCDF'),
    ('uint8_t', 'silk_gain_iCDF'), ('uint8_t', 'silk_delta_gain_iCDF'),
    ('uint8_t', 'silk_pitch_lag_iCDF'), ('uint8_t', 'silk_pitch_delta_iCDF'), ('uint8_t', 'silk_pitch_contour_iCDF'),
    ('uint8_t', 'silk_pitch_contour_NB_iCDF'), ('uint8_t', 'silk_pitch_contour_10_ms_iCDF'),
    ('uint8_t', 'silk_pitch_contour_10_ms_NB_iCDF'),
    ('uint8_t', 'silk_pulses_per_block_iCDF'), ('uint8_t', 'silk_rate_levels_iCDF'),
    ('uint8_t', 'silk_shell_code_table0'), ('uint8_t', 'silk_shell_code_table1'), ('uint8_t', 'silk_shell_code_table2'),
    ('uint8_t', 'silk_shell_code_table3'), ('uint8_t', 'silk_shell_code_table_offsets'), ('uint8_t', 'silk_sign_iCDF'),
    ('uint8_t', 'silk_LTP_per_index_iCDF'), ('uint8_t', 'silk_LTP_gain_iCDF_0'), ('uint8_t', 'silk_LTP_gain_iCDF_1'),
    ('uint8_t', 'silk_LTP_gain_iCDF_2'), ('int8_t', 'silk_LTP_gain_vq_0'), ('int8_t', 'silk_LTP_gain_vq_1'),
    ('int8_t', 'silk_LTP_gain_vq_2'),
    ('uint8_t', 'silk_NLSF_CB1_NB_MB_Q8'), ('int16_t', 'silk_NLSF_CB1_Wght_Q9'), ('uint8_t', 'silk_NLSF_CB1_iCDF_NB_MB'),
    ('uint8_t', 'silk_NLSF_CB2_SELECT_NB_MB'), ('uint8_t', 'silk_NLSF_CB2_iCDF_NB_MB'), ('uint8_t', 'silk_NLSF_PRED_NB_MB_Q8'),
    ('int16_t', 'silk_NLSF_DELTA_MIN_NB_MB_Q15'),
    ('uint8_t', 'silk_NLSF_CB1_WB_Q8'), ('int16_t', 'silk_NLSF_CB1_WB_Wght_Q9'), ('uint8_t', 'silk_NLSF_CB1_iCDF_WB'),
    ('uint8_t', 'silk_NLSF_CB2_SELECT_WB'), ('uint8_t', 'silk_NLSF_CB2_iCDF_WB'), ('uint8_t', 'silk_NLSF_PRED_WB_Q8'),
    ('int16_t', 'silk_NLSF_DELTA_MIN_WB_Q15'),
    ('int8_t', 'silk_CB_lags_stage2'), ('int8_t', 'silk_CB_lags_stage3'), ('int8_t', 'silk_CB_lags_stage2_10_ms'),
    ('int8_t', 'silk_CB_lags_stage3_10_ms'),
    ('int16_t', 'silk_LSFCosTab_FIX_Q12'),
    ('int16_t', 'silk_resampler_up2_hq_0'), ('int16_t', 'silk_resampler_up2_hq_1'), ('int16_t', 'silk_resampler_frac_FIR_12'),
]
o = ['// Gerado por tools/gen_silk_tables.py — NÃO EDITAR.',
     '// Tabelas do decodificador SILK, extraídas da implementação de referência do Opus',
     '// (RFC 6716; libopus, Copyright (c) Xiph.Org Foundation, Skype Limited e outros).',
     '// Licença BSD de 3 cláusulas: veja o README do projeto.',
     '#pragma once', '#include <cstdint>', '']
for typ, name in want:
    m = re.search(r'\b' + re.escape(name) + r'\s*(\[[^\]]*\]\s*)+=\s*\{(.*?)\}\s*;', text, flags=re.S)
    if not m: sys.exit('faltou ' + name)
    body = re.sub(r'SILK_FIX_CONST\(\s*([-0-9.eE]+)\s*,\s*(\d+)\s*\)', fix, m.group(2))
    vals = [v.strip() for v in body.replace('{', ' ').replace('}', ' ').split(',') if v.strip()]
    env = {'OFFSET_VL_Q10': 32, 'OFFSET_VH_Q10': 100, 'OFFSET_UVL_Q10': 100, 'OFFSET_UVH_Q10': 240}
    vals = [str(int(eval(v, env))) for v in vals]
    cname = 'k' + name[5:] if name.startswith('silk_') else name
    lines = []
    for i in range(0, len(vals), 16): lines.append('    ' + ', '.join(vals[i:i + 16]) + ',')
    o.append(f'static const {typ} {cname}[{len(vals)}] = {{')
    o += lines
    o.append('};')
open(out, 'w').write('\n'.join(o) + '\n')
print('ok', len(want), 'tabelas')
