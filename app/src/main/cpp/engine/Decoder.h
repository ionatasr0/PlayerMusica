// PlayerMusica — interface comum dos decodificadores próprios.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include "Source.h"

namespace pm {

struct StreamInfo {
    int sampleRate = 0;
    int channels = 0;
    int bitsPerSample = 0;     // 0 = não se aplica (ex.: MP3)
    int64_t totalFrames = -1;  // frames PCM (amostras por canal); -1 = desconhecido
    int bitrateKbps = 0;
    std::string codec;         // "MP3", "FLAC", "WAV"...
};

class Decoder {
public:
    virtual ~Decoder() = default;
    // Abre e lê cabeçalhos. A fonte deve permanecer viva enquanto o decoder existir.
    virtual bool open(Source* src, std::string* error) = 0;
    const StreamInfo& info() const { return info_; }
    // Decodifica até maxFrames frames, intercalados, em float [-1, 1].
    // out precisa de espaço para maxFrames * channels. Retorna frames (0 = fim, <0 = erro).
    virtual int read(float* out, int maxFrames) = 0;
    // Posiciona na amostra exata `frame` (precisão de amostra).
    virtual bool seek(int64_t frame) = 0;

protected:
    StreamInfo info_;
};

enum class Format { Unknown, Wav, Flac, Mp3, Ogg, Mp4, Wma, Ape, Aac, Matroska };

// Identifica o formato pelos bytes do arquivo (não confia na extensão).
Format sniffFormat(Source* src);
const char* formatName(Format f);
// Cria o decoder certo. nullptr + error se o formato ainda não tem decoder.
std::unique_ptr<Decoder> createDecoder(Source* src, std::string* error);

} // namespace pm
