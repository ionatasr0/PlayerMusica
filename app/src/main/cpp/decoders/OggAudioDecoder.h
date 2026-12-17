// PlayerMusica — base para codecs em Ogg (Vorbis, Opus): linha do tempo por granule,
// corte de início/fim, busca com pré-rolagem.
#pragma once
#include "../engine/Decoder.h"
#include "OggDemuxer.h"
#include <vector>

namespace pm {

class OggAudioDecoder : public Decoder {
public:
    int read(float* out, int maxFrames) override;
    bool seek(int64_t frame) override;

protected:
    // Decodifica um pacote de áudio e acrescenta as amostras em pend_ (intercaladas).
    virtual void decodeAudioPacket(const std::vector<uint8_t>& pkt) = 0;
    // Zera o estado do codec (antes de recomeçar a decodificar de outro ponto).
    virtual void resetCodec() = 0;
    // Termina a abertura: depois dos cabeçalhos, com dataStart_, origin_ e preroll_ definidos.
    void finishOpen(int64_t lastGranule);

    OggDemuxer ogg_;
    int64_t dataStart_ = 0;     // offset da 1ª página de áudio
    int64_t origin_ = 0;        // granule da amostra 0 (pré-skip do Opus, por exemplo)
    int64_t preroll_ = 0;       // amostras a decodificar antes do alvo numa busca
    int64_t total_ = 0;
    std::vector<float> pend_;

private:
    bool pump();
    void restart(bool fromStart, int64_t target);
    size_t pendPos_ = 0;
    bool anchored_ = false, atStart_ = true, eos_ = false;
    int64_t pendStart_ = 0, discardUntil_ = 0;
};

} // namespace pm
