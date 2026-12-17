// PlayerMusica — base para codecs Xiph (Vorbis, Opus) em Ogg ou Matroska/WebM:
// linha do tempo por granule (Ogg) ou por tempo de bloco (Matroska), corte de
// início/fim, busca com pré-rolagem.
#pragma once
#include "../engine/Decoder.h"
#include "OggDemuxer.h"
#include "MatroskaDemuxer.h"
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
    // Em Matroska, lastGranule = posição absoluta (em amostras) do fim do áudio.
    void finishOpen(int64_t lastGranule);
    // Matroska: abre o contêiner se o arquivo começa com EBML. Devolve false sem erro se não for.
    bool openMatroska(Source* src, MatroskaDemuxer::Codec want, std::string* error, bool* isMkv);
    int64_t nsToSamples(int64_t ns) const;
    // Matroska: duração (em amostras de saída) de um quadro, pelos primeiros bytes.
    // Chamado em ordem a partir do 1º quadro; scanReset() recomeça a contagem.
    virtual void scanReset() {}
    virtual int64_t scanFrame(const std::vector<uint8_t>& head) { return 0; }

    OggDemuxer ogg_;
    MatroskaDemuxer mkv_;
    bool useMkv_ = false;
    int64_t dataStart_ = 0;     // offset da 1ª página de áudio
    int64_t origin_ = 0;        // granule da amostra 0 (pré-skip do Opus, por exemplo)
    int64_t preroll_ = 0;       // amostras a decodificar antes do alvo numa busca
    int64_t total_ = 0;
    std::vector<float> pend_;

private:
    bool pump();
    // Matroska: posição exata (fim do 1º quadro, como o granule do Ogg) de cada cluster.
    int64_t clusterAnchor(size_t idx);
    std::vector<int64_t> clusterEnd0_;     // -1 = cluster sem quadros da faixa
    int64_t scanPos_ = 0;
    int64_t mkvAnchor_ = -1;
    void restart(bool fromStart, int64_t target);
    size_t pendPos_ = 0;
    bool anchored_ = false, atStart_ = true, eos_ = false;
    int64_t pendStart_ = 0, discardUntil_ = 0;
};

} // namespace pm
