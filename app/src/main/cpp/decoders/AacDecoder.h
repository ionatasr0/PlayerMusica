// PlayerMusica — decoder AAC (M4A/MP4 e ADTS .aac), sobre o núcleo AacCore.
#pragma once
#include "../engine/Decoder.h"
#include "AacCore.h"
#include "Mp4Demuxer.h"
#include <memory>

namespace pm {

class AacDecoder final : public Decoder {
public:
    // adts = true para fluxo .aac cru com cabeçalhos ADTS.
    explicit AacDecoder(bool adts) : adts_(adts) {}
    bool open(Source* src, std::string* error) override;
    int read(float* out, int maxFrames) override;
    bool seek(int64_t frame) override;

private:
    bool openAdts(std::string* error);
    void setupSbr();
    bool decodePacket(size_t i, bool indexOnly = false);
    int64_t packetTime(size_t i) const;       // em amostras de saída
    size_t packetAt(int64_t t) const;

    bool adts_;
    Source* src_ = nullptr;
    Mp4Demuxer mp4_;
    std::vector<Mp4Demuxer::Sample> packets_;
    AacCore core_;
    // Estado antes de cada grupo de 32 pacotes já lidos em sequência.
    std::vector<uint32_t> noiseIndex_;
    double timeScale_ = 1.0;                   // amostras de saída por unidade de tempo do contêiner
    int64_t skip_ = 0, end_ = 0;               // em amostras de saída (absolutas)
    int64_t pos_ = 0;                          // próxima amostra a entregar (absoluta)
    size_t next_ = 0;                          // próximo pacote a decodificar
    std::vector<uint8_t> pkt_;
    std::vector<float> pcm_;
    int64_t pcmStart_ = 0;                     // tempo absoluto da 1ª amostra em pcm_
    int pcmLen_ = 0;
};

} // namespace pm
