import subprocess, sys, numpy as np, os
tool, ff, d = sys.argv[1], sys.argv[2], sys.argv[3]
files = sorted(f for f in os.listdir(d) if f.split('.')[-1] in ('wav','flac','mp3'))
fail = 0
for f in files:
    p = os.path.join(d, f)
    info = subprocess.run([ff, '-v', 'error', '-i', p, '-f', 'null', '-'], capture_output=True)
    ch = 1 if ('mono' in f or 'w8m' in f) else 2
    ref = np.frombuffer(subprocess.run([ff, '-v', 'error', '-i', p, '-f', 'f32le', '-ac', str(ch), '-'], capture_output=True).stdout, dtype=np.float32)
    r = subprocess.run([tool, p, os.environ.get('TMPDIR','/tmp')+'/out.f32'], capture_output=True, text=True)
    if r.returncode != 0:
        print(f'{f:14s} ERRO {r.stderr.strip()}'); fail += 1; continue
    mine = np.fromfile(os.environ.get('TMPDIR','/tmp')+'/out.f32', dtype=np.float32)
    n = min(len(mine), len(ref))
    diff = mine[:n] - ref[:n]
    snr = 10*np.log10(np.sum(ref[:n].astype(np.float64)**2) / max(np.sum(diff.astype(np.float64)**2), 1e-30))
    # seek test: start at 3.3 s
    sr = int(r.stderr.split(' Hz')[0].split()[-1])
    sf = int(sr * 3.3)
    subprocess.run([tool, p, os.environ.get('TMPDIR','/tmp')+'/seek.f32', str(sf)], capture_output=True)
    sk = np.fromfile(os.environ.get('TMPDIR','/tmp')+'/seek.f32', dtype=np.float32)
    seg = mine[sf*ch:]
    m = min(len(sk), len(seg))
    sdiff = sk[:m] - seg[:m]
    # tolerate MP3 pre-roll transient: measure after 100 ms
    skip = int(sr*0.0)*ch
    ssnr = 10*np.log10(np.sum(seg[skip:m].astype(np.float64)**2) / max(np.sum(sdiff[skip:].astype(np.float64)**2), 1e-30))
    ok = snr > (90 if not f.endswith('mp3') else 40) and len(mine) == len(ref) and ssnr > 40 and len(sk) == len(seg)
    if not ok: fail += 1
    print(f'{f:14s} {"OK " if ok else "FALHA"} len {len(mine)//ch}/{len(ref)//ch}  SNR {snr:6.1f} dB  maxErr {np.max(np.abs(diff)) if n else 0:.2e}  seek SNR {ssnr:6.1f} dB len {len(sk)//ch}/{len(seg)//ch} | {r.stderr.strip().splitlines()[-1]}')
print('falhas:', fail)
