#!/usr/bin/env python3
"""Compara o decodificador próprio com o ffmpeg em formatos com perdas.
uso: compare_lossy.py decode_tool arquivo... [--min-snr 60]
Mede SNR contra a referência, comprimento exato e seek (3.3 s)."""
import subprocess, sys, numpy as np, os, json
args = sys.argv[1:]
minsnr = 60.0
if '--min-snr' in args:
    i = args.index('--min-snr'); minsnr = float(args[i+1]); del args[i:i+2]
tool, files = args[0], args[1:]
tmp = os.environ.get('TMPDIR', '/tmp')
fail = 0
for p in files:
    f = os.path.basename(p)
    pr = json.loads(subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'a:0', '-show_entries', 'stream=channels,sample_rate',
                                    '-of', 'json', p], capture_output=True, text=True).stdout)['streams'][0]
    ch = int(pr['channels'])
    dec = ['-c:a', 'libopus', '-request_sample_fmt', 'flt'] if p.endswith('.opus') else []
    ref = np.frombuffer(subprocess.run(['ffmpeg', '-v', 'error'] + dec + ['-i', p, '-f', 'f32le', '-ac', str(ch), '-'], capture_output=True).stdout, dtype=np.float32)
    r = subprocess.run([tool, p, tmp + '/out.f32'], capture_output=True, text=True)
    if r.returncode != 0:
        print(f'{f:16s} ERRO {r.stderr.strip()}'); fail += 1; continue
    mine = np.fromfile(tmp + '/out.f32', dtype=np.float32)
    n = min(len(mine), len(ref))
    d = (mine[:n] - ref[:n]).astype(np.float64)
    snr = 10 * np.log10(np.sum(ref[:n].astype(np.float64) ** 2) / max(np.sum(d ** 2), 1e-30))
    sr = int(r.stderr.split(' Hz')[0].split()[-1])
    sf = int(sr * 3.3)
    subprocess.run([tool, p, tmp + '/seek.f32', str(sf)], capture_output=True)
    sk = np.fromfile(tmp + '/seek.f32', dtype=np.float32)
    seg = mine[sf * ch:]
    m = min(len(sk), len(seg))
    sd = (sk[:m] - seg[:m]).astype(np.float64)
    ssnr = 10 * np.log10(np.sum(seg[:m].astype(np.float64) ** 2) / max(np.sum(sd ** 2), 1e-30))
    if p.endswith('.opus') and ssnr <= 40:
        # SILK depois de um seek não reconverge (é o comportamento normativo): compara com o seek do libopus
        rs = np.frombuffer(subprocess.run(['ffmpeg', '-v', 'error', '-ss', '3.3'] + dec + ['-i', p, '-f', 'f32le', '-ac', str(ch), '-'],
                                          capture_output=True).stdout, dtype=np.float32)
        m2 = min(len(rs), len(sk))
        sd2 = (sk[:m2] - rs[:m2]).astype(np.float64)
        ssnr = 10 * np.log10(np.sum(rs[:m2].astype(np.float64) ** 2) / max(np.sum(sd2 ** 2), 1e-30))
    # o ffmpeg não corta o enchimento final do MP4 (edit list); aceita saída um pouco menor
    lenok = len(mine) == len(ref) or (p.endswith('.m4a') and 0 < len(ref) - len(mine) < 2048 * ch)
    ok = snr > minsnr and lenok and ssnr > 40 and len(sk) == len(seg)
    if not ok: fail += 1
    print(f'{f:16s} {"OK " if ok else "FALHA"} len {len(mine)//ch}/{len(ref)//ch} SNR {snr:6.1f} dB maxErr {np.max(np.abs(d)) if n else 0:.1e} '
          f'seek {ssnr:6.1f} dB len {len(sk)//ch}/{len(seg)//ch} | {r.stderr.strip().splitlines()[0]}')
print('falhas:', fail)
