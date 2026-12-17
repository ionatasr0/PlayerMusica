// PlayerMusica — Windows Media Audio v1/v2 em ASF. Decodificador escrito para o PlayerMusica;
// as tabelas de códigos vêm do FFmpeg (LGPL 2.1+, ver wma_tables.inc).
#pragma once
#include "../engine/Decoder.h"
#include "../dsp/Bits.h"
#include "../dsp/Mdct.h"
#include "AsfDemuxer.h"
#include <vector>

namespace pm {

class WmaDecoder final : public Decoder {
public:
    bool open(Source* src, std::string* error) override;
    int read(float* out, int maxFrames) override;
    bool seek(int64_t frame) override;

private:
    static constexpr int kMaxCh = 2, kBlockMaxSize = 1 << 11, kNbSizes = 5, kHighBandMax = 16, kNoiseSize = 8192;

    bool initCodec(std::string* error);
    void resetState();
    bool decodeSuperframe(const uint8_t* buf, int size);   // acrescenta saída em pend_
    bool decodeFrame();
    int decodeBlock();                                     // 1 = fim do quadro, 0 = continua, <0 erro
    bool decodeExpVlc(int ch);
    void decodeExpLsp(int ch);
    bool runLevelDecode(int tindex, float* ptr, int numCoefs, int blockLen, int coefNbBits);
    void window(float* out);
    float powM14(float x) const;
    bool pump();

    AsfDemuxer asf_;
    Source* src_ = nullptr;

    // parâmetros
    int version_ = 2, nch_ = 2, rate_ = 0, bitrate_ = 0, blockAlign_ = 0;
    bool useExpVlc_ = false, useBitReservoir_ = false, useVariableBlockLen_ = false, useNoiseCoding_ = false;
    int byteOffsetBits_ = 0;
    int frameLenBits_ = 11, frameLen_ = 2048, nbBlockSizes_ = 1;
    int exponentSizes_[kNbSizes] = {};
    uint16_t exponentBands_[kNbSizes][25] = {};
    int highBandStart_[kNbSizes] = {}, coefsStart_ = 0, coefsEnd_[kNbSizes] = {};
    int exponentHighSizes_[kNbSizes] = {}, exponentHighBands_[kNbSizes][kHighBandMax] = {};
    Huffman expVlc_, hgainVlc_, coefVlc_[2];
    std::vector<uint16_t> runTable_[2];
    std::vector<float> levelTable_[2];
    float noiseTable_[kNoiseSize];
    float noiseMult_ = 0;
    float lspCos_[kBlockMaxSize], lspPowE_[256], lspPowM1_[128], lspPowM2_[128];
    std::vector<float> windows_[kNbSizes];
    Imdct mdct_[kNbSizes];

    // estado
    BitBuf gb_;
    int resetBlockLengths_ = 1, blockLenBits_ = 11, nextBlockLenBits_ = 11, prevBlockLenBits_ = 11;
    int blockLen_ = 2048, blockPos_ = 0;
    int msStereo_ = 0, channelCoded_[kMaxCh] = {};
    int exponentsBsize_[kMaxCh] = {}, exponentsInit_[kMaxCh] = {};
    int highBandCoded_[kMaxCh][kHighBandMax] = {}, highBandValues_[kMaxCh][kHighBandMax] = {};
    float exponents_[kMaxCh][kBlockMaxSize], maxExponent_[kMaxCh] = {1, 1};
    float coefs1_[kMaxCh][kBlockMaxSize], coefs_[kMaxCh][kBlockMaxSize];
    float output_[kBlockMaxSize * 2];
    float frameOut_[kMaxCh][kBlockMaxSize * 2];
    int noiseIndex_ = 0;
    std::vector<uint8_t> lastSuperframe_;
    int lastSuperframeLen_ = 0, lastBitoffset_ = 0;

    // linha do tempo
    std::vector<float> pend_;
    size_t pendPos_ = 0;
    int64_t pos_ = 0;          // posição (em amostras de saída) do início de pend_
    int64_t discardUntil_ = 0, total_ = -1;
    int64_t skipStart_ = 0;    // atraso do decodificador cortado no início
    bool eof_ = false;
};

} // namespace pm
