"""Compara clipes curtos em PCM float32 e testa o seek contra a leitura linear."""
import json
import math
from fractions import Fraction
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

EXTENSIONS = {'.wav', '.flac', '.mp3', '.m4a', '.mp4', '.aac', '.opus',
              '.ogg', '.oga', '.wma', '.ape'}


def run(*args):
    return subprocess.run(args, capture_output=True, check=True, timeout=60)


def compare(actual, expected, exact):
    n = min(actual.size, expected.size)
    if not n or not np.isfinite(actual).all() or not np.isfinite(expected).all():
        return False, 'PCM vazio ou não finito'
    ref = expected[:n].astype(np.float64)
    diff = actual[:n] - ref
    error = np.sum(diff ** 2)
    power = np.sum(ref ** 2)
    snr = (math.inf if error == 0 else
           10 * math.log10(power / error) if power else -math.inf)
    ok = actual.size == expected.size and (error == 0 if exact else snr > 40)
    return ok, f'{snr:.1f} dB ({actual.size}/{expected.size} amostras)'


def check(tool, ffmpeg, path, directory):
    out = directory / 'linear.f32'
    result = run(tool, path, out)
    info = re.search(r'^(.+?) (\d+) Hz (\d+) ch ', result.stderr.decode(), re.M)
    if not info:
        raise ValueError('metadados ausentes')
    codec, rate, channels = info.groups()
    rate, channels = int(rate), int(channels)
    if min(rate, channels) <= 0:
        raise ValueError('taxa ou canais inválidos')
    # Sem -ac ou -ar para não mascarar divergências de formato.
    ref = run(ffmpeg, '-v', 'error', '-xerror', '-i', path, '-map', '0:a:0',
              '-af', 'asetpts=N/SR/TB', '-f', 'f32le', '-').stdout
    expected = np.frombuffer(ref, dtype='<f4')
    actual = np.fromfile(out, dtype=np.float32)
    if actual.size < 2 * channels or actual.size % channels:
        raise ValueError('PCM incompleto ou curto demais para seek')
    exact = codec.upper().startswith(('WAV', 'FLAC', 'ALAC', 'APE', 'WMA LOSSLESS'))
    # O último pacote AAC pode incluir preenchimento além da duração editada.
    # A duração vem do contêiner, nunca do comprimento retornado pelo decoder.
    padding = 0
    if codec == 'AAC' and path.suffix.lower() in ('.mp4', '.m4a'):
        probe = Path(ffmpeg).with_name('ffprobe')
        stream = json.loads(run(str(probe), '-v', 'error', '-select_streams', 'a:0',
                                '-show_entries', 'stream=duration_ts,time_base',
                                '-of', 'json', path).stdout)['streams'][0]
        if 'duration_ts' in stream:
            frames = Fraction(stream['time_base']) * stream['duration_ts'] * rate
            extra = expected.size - int(frames) * channels
            if frames.denominator == 1 and 0 < extra < 1024 * channels and extra % channels == 0:
                padding = extra // channels
                expected = expected[:-extra]
    linear_ok, linear = compare(actual, expected, exact)
    if padding:
        linear += f' (referência com {padding} quadros de preenchimento)'
    frame = min(int(rate * 3.3), actual.size // channels // 2)
    seek = directory / 'seek.f32'
    run(tool, path, seek, str(frame))
    seek_ok, detail = compare(np.fromfile(seek, dtype=np.float32),
                              actual[frame * channels:], exact)
    return linear_ok and seek_ok, f'{codec} linear {linear}, seek {detail}'


def main(tool, ffmpeg, folder):
    files = sorted(p for p in Path(folder).iterdir()
                   if p.is_file() and p.suffix.lower() in EXTENSIONS)
    if not files:
        sys.exit('Nenhum arquivo de teste reconhecido')
    failures = 0
    for path in files:
        try:
            with tempfile.TemporaryDirectory() as tmp:
                ok, detail = check(tool, ffmpeg, path, Path(tmp))
        except subprocess.CalledProcessError as exc:
            ok, detail = False, f'{exc} {exc.stderr.decode(errors="replace")[-400:]}'
        except (OSError, ValueError, subprocess.TimeoutExpired) as exc:
            ok, detail = False, str(exc)
        print(path.name, 'OK' if ok else 'FALHA', detail)
        failures += int(not ok)
    print(f'falhas: {failures}/{len(files)}')
    return int(failures > 0)


if __name__ == '__main__':
    if len(sys.argv) != 4:
        sys.exit('uso: compare_decoders.py ./decode_tool ffmpeg pasta')
    sys.exit(main(*sys.argv[1:]))
