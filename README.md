# PlayerMusica

Player de música para Android 8+ com **motor de áudio e decodificadores próprios** (C++),
interface em Jetpack Compose com tema escuro e animações fluidas.

## Status — Fase 1

| Formato | Decodificador | Status |
|---|---|---|
| MP3 (MPEG-1/2/2.5 Layer III) | próprio, do zero | ✅ tocando (gapless via tag LAME, seek exato) |
| FLAC (8–32 bits, até 8 canais) | próprio, do zero | ✅ tocando (bit-exato) |
| WAV / RF64 (PCM 8–32, float, A-law, µ-law) | próprio, do zero | ✅ tocando (bit-exato) |
| M4A (AAC/ALAC), Opus, OGG Vorbis, WMA, APE | — | 🔜 fase 2 (aparecem na biblioteca com o selo "fase 2") |

### Validação dos decodificadores
Comparados amostra a amostra com uma referência (`tools/compare_decoders.py`):

- **WAV e FLAC**: idênticos bit a bit (erro máximo 0).
- **MP3**: ~115–119 dB de SNR (diferença só de arredondamento em ponto flutuante) em CBR,
  VBR, 320 kbps, mono, MPEG-2 (22 kHz), MPEG-2.5 (8 kHz), estéreo e joint stereo.
- **Duração gapless** exata e **seek com precisão de amostra** em todos os casos.
- Motor testado com AddressSanitizer: transição entre faixas sem nenhuma amostra de silêncio.

## Arquitetura

```
app/src/main/cpp/
  engine/     Source (I/O por fd), Decoder (interface), DecoderFactory (detecta formato pelos bytes),
              Resampler (sinc polifásico 32 taps, janela Kaiser), RingBuffer (SPSC sem locks),
              Engine (thread de decodificação, gapless, fades anti-clique, marcadores de posição)
  decoders/   WavDecoder, FlacDecoder, Mp3Decoder (+ mp3_tables.inc: tabelas da norma ISO)
  output/     AAudioOutput (Android 8.1+), OpenSLOutput (Android 8.0)
  jni/        ponte JNI
  test/       ferramentas de teste no host (Linux), fora do APK
app/src/main/java/com/ionatas/playermusica/
  engine/     NativeEngine.kt (wrapper JNI)
  data/       biblioteca (MediaStore + varredura de pastas), leitor de tags próprio
              (letras ID3 USLT/SYLT, FLAC Vorbis Comment, .lrc), capas, parser LRC
  playback/   PlayerController (fila, aleatório, repetir, gapless, foco de áudio),
              PlaybackService (notificação, tela de bloqueio, botões Bluetooth)
  ui/         Compose: Faixas/Artistas/Álbuns (hotbar), detalhes, mini player arrastável,
              player completo, letras sincronizadas, fila com arrastar e deslizar
```

## Recursos do player
- Play/pause, anterior/próxima, barra de tempo com arraste (interpolada a cada frame)
- Fila: tocar qualquer faixa, **arrastar para reordenar**, **deslizar para remover**,
  ordenar próximas (título/artista/álbum/duração), embaralhar, limpar, "tocar a seguir"
- Aleatório e repetir (desligado / tudo / uma), fila restaurada ao reabrir o app
- Letras: `.lrc` ao lado do arquivo, ou embutidas (USLT/SYLT, LYRICS/SYNCEDLYRICS);
  sincronizadas rolam sozinhas e tocar numa linha pula para aquele trecho
- Cor de destaque extraída da capa; capa "respira" ao pausar; deslizar na capa troca de faixa
- Biblioteca ordenável (título, artista, álbum, data, duração, pasta) e filtrável por pasta; busca

## Compilar
Requer Android SDK (API 35) e NDK 27.

```
./gradlew assembleRelease
```
Gera um APK por arquitetura em `app/build/outputs/apk/release/` (arm64 é o dos celulares atuais).

### Testar os decodificadores no PC (Linux)
```
clang++ -std=c++17 -O2 -o decode_tool app/src/main/cpp/test/decode_tool.cpp \
  app/src/main/cpp/engine/DecoderFactory.cpp app/src/main/cpp/decoders/*.cpp
./decode_tool musica.mp3 saida.f32
```

## Créditos de dados
As tabelas Huffman e a janela de síntese do MP3 são dados da norma ISO/IEC 11172-3,
convertidos por `tools/gen_mp3_tables.py` a partir das tabelas de domínio público do PDMP3.
Toda a lógica de decodificação é própria.
