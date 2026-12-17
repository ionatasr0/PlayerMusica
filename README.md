# PlayerMusica

### Lume 0.3.1 • WMA Lossless experimental

Leitura nativa de ASF 0x0163 estéreo, 16 bits, 44,1 ou 48 kHz, configuração 0x01A1. Validado com um fluxo de 44,1 kHz. Perfis com MCLMS, LPC, codificação aritmética, 24 bits, WMA Pro e Voice continuam fora do escopo. O reposicionamento pode percorrer os quadros desde o início.

Referência técnica de interoperabilidade e validação externa de PCM: https://ffmpeg.org/doxygen/trunk/wmalosslessdec_8c_source.html . O novo módulo não vincula bibliotecas FFmpeg.


Player de música para Android 8+ com **motor de áudio e decodificadores próprios** (C++),
interface em Jetpack Compose com tema escuro e animações fluidas.

## Status dos decodificadores

| Formato | Decodificador | Status |
|---|---|---|
| MP3 (MPEG-1/2/2.5 Layer III) | próprio, do zero | ✅ tocando (gapless via tag LAME, seek exato) |
| FLAC (8–32 bits, até 8 canais) | próprio, do zero | ✅ tocando (bit-exato) |
| WAV / RF64 (PCM 8–32, float, A-law, µ-law) | próprio, do zero | ✅ tocando (bit-exato) |
| M4A (AAC/ALAC), Opus, OGG Vorbis, WMA, APE | próprios | Implementados no núcleo C++. Validação parcial, veja os testes abaixo. |
| WebM / MKA (Opus e Vorbis) | próprio, do zero (demuxer EBML) | ✅ tocando (mesmas amostras do caminho Ogg, seek exato) |
| HE-AAC v1 (SBR) e v2 (Parametric Stereo), M4A e ADTS | próprio, do zero | ✅ tocando (~133 dB vs ffmpeg, seek exato) |

### Validação dos decodificadores
Comparados amostra a amostra com uma referência (`tools/compare_decoders.py`):

- **WAV e FLAC**: idênticos bit a bit (erro máximo 0).
- **MP3**: ~115–119 dB de SNR (diferença só de arredondamento em ponto flutuante) em CBR,
  VBR, 320 kbps, mono, MPEG-2 (22 kHz), MPEG-2.5 (8 kHz), estéreo e joint stereo.
- **Duração gapless** exata e **seek com precisão de amostra** em todos os casos.
- Motor testado com AddressSanitizer: transição entre faixas sem nenhuma amostra de silêncio.

### WebM / Matroska (Opus e Vorbis)
Demuxer EBML próprio (`decoders/MatroskaDemuxer.cpp`): pega a 1ª faixa de áudio Opus ou Vorbis,
aceita clusters de tamanho desconhecido (gravações de navegador/MediaRecorder), laçamento
Xiph/EBML/fixo e compressão "header stripping". O fim vem do `DiscardPadding` aplicado às
amostras decodificadas e o seek usa a posição exata de cada cluster (somando a duração dos
pacotes pelo TOC do Opus ou pelo tamanho de bloco do Vorbis), não os tempos arredondados em ms.

- Saída idêntica à dos mesmos pacotes remuxados para Ogg; tamanho igual ao do ffmpeg em todos os testes.
- Seek com precisão de amostra (Opus 2.5–60 ms, mono/estéreo/5.1, Vorbis mono/estéreo/5.1, WebM com vídeo).
- Arquivo de 1 hora: abrir ~7–10 ms, 1º seek ~25 ms (host x86).
- Na biblioteca, `.webm` com imagem (largura > 0 no MediaStore) é tratado como vídeo e fica de fora.

### HE-AAC (SBR e Parametric Stereo)
SBR (`decoders/AacSbr.cpp`) e PS (`decoders/AacPs.cpp`) escritos a partir da ISO/IEC 14496-3,
com bancos QMF de 32/64 bandas, gerador de alta frequência e filtragem inversa, envelope com
limitador, e PS com banco híbrido de 20/34 bandas, decorrelação e IPD/OPD. As tabelas Huffman
e de janela saem de `tools/gen_sbr_tables.py` (geradas das tabelas LGPL do FFmpeg).
A sinalização pode ser explícita (AudioSpecificConfig com AOT 5/29 ou extensão 0x2b7) ou
implícita (só os elementos FIL, comum em ADTS). Neste caso os primeiros pacotes são
decodificados para detectar o SBR. Mono com SBR implícito sai em estéreo, já que o PS pode
aparecer depois (igual ao ffmpeg).

- Amostras reais v1/v2 (ADTS e remuxadas para M4A): ~133 dB, alinhamento e tamanho iguais aos do ffmpeg.
- Fluxos sintéticos com dados SBR/PS aleatórios válidos (`tools/sbrgen.py`, todos os caminhos:
  acoplamento, harmônicos, grades FIXFIX/FIXVAR/VARFIX/VARVAR, IID/ICC/IPD/OPD 20 e 34 bandas):
  121–138 dB. Os piores quadros de PS (~100 dB) estão na mesma faixa que o próprio ffmpeg
  C × SIMD.
- Seek com 3 pacotes de pré-rolagem. Começar no meio do fluxo dá o mesmo resultado que o
  ffmpeg cortando no mesmo pacote.
- Fuzz com ASan/UBSan nos fluxos reais e sintéticos.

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

### Testar os decodificadores no Linux

Use C++17, Python 3 com NumPy, FFmpeg e FFprobe. O FFmpeg serve apenas como referência no host.
Execute na raiz do repositório, em Bash.

```bash
src=app/src/main/cpp
g++ -std=c++17 -O2 -o decode_tool "$src/test/decode_tool.cpp" \
  "$src/engine/DecoderFactory.cpp" "$src"/decoders/*.cpp \
  "$src"/decoders/opus/*.cpp "$src/dsp/Mdct.cpp"

d=$(mktemp -d)
ffmpeg -v error -f lavfi -i 'anoisesrc=d=4.1:r=44100:a=0.08:seed=536' -ac 2 "$d/test.wav"
for pair in flac:flac libmp3lame:mp3 alac:m4a libopus:opus libvorbis:ogg wmav2:wma; do
  ffmpeg -v error -i "$d/test.wav" -c:a "${pair%:*}" "$d/${pair/:/.}" || exit 1
done
ffmpeg -v error -i "$d/test.wav" -af 'aresample=48000,atrim=end_sample=196608' \
  -c:a aac -aac_pns 0 "$d/control.m4a"
python3 tools/compare_decoders.py ./decode_tool ffmpeg "$d"
```

O teste usa clipes curtos em memória. Compara a saída float32 com a referência e o
seek com a decodificação linear do próprio motor. Exige comprimentos iguais e
erro zero para WAV, FLAC, ALAC e APE, ou SNR acima de 40 dB nos demais casos.
O código de saída é diferente de zero em caso de divergência ou pasta vazia.
A comparação em float32 não comprova saída bit-perfect no Android.
O roteiro não gera APE. Para testar esse formato, inclua um clipe APE na pasta.

#### Teste de regressão AAC em M4A

O controle acima usa blocos completos sem síntese perceptual de ruído (PNS).
Para reproduzir também os dois casos de AAC a 44,1 kHz, execute na mesma sessão.

```bash
ffmpeg -v error -i "$d/test.wav" -c:a aac "$d/default.m4a"
ffmpeg -v error -i "$d/test.wav" -c:a aac -aac_pns 0 "$d/no_pns.m4a"
python3 tools/compare_decoders.py ./decode_tool ffmpeg "$d"
```

No ensaio com a revisão bca0f6b, o motor entregou os 180810 quadros originais
e a referência devolveu 181248 nos dois arquivos. No trecho comum, a SNR passou
de 7,8 para 135,5 dB ao desativar PNS no codificador. A correção do ganho PNS elevou a SNR linear a 135,4 dB no clipe padrão.
O teste remove apenas o preenchimento final da referência comprovado pela duração
do contêiner, limitado a menos de um bloco AAC. O seek restaura a sequência PNS
a partir de um índice criado durante a leitura. O primeiro salto distante pode
exigir a leitura de pacotes intermediários sem síntese de PCM.

## Testes do Lume 0.2

29 clipes sintéticos comparados em Linux, com AddressSanitizer e UBSan. Incluem
10 quadros APE sintéticos e um AAC de 14 s. A saída física do Android e o
consumo de bateria exigem avaliação em aparelho. Esta versão usa assinatura
de teste e um identificador separado do PlayerMusica.

## Créditos de dados
As tabelas Huffman e a janela de síntese do MP3 são dados da norma ISO/IEC 11172-3,
convertidos por `tools/gen_mp3_tables.py` a partir das tabelas de domínio público do PDMP3.
Toda a lógica de decodificação é própria.
