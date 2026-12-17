// PlayerMusica — Apple Lossless (ALAC) em M4A, escrito para o PlayerMusica.
#pragma once
#include "../engine/Decoder.h"
#include "../dsp/Bits.h"
#include "Mp4Demuxer.h"
#include <vector>

namespace pm {

class AlacDecoder final : public Decoder {
public:
    bool open(Source* src, std::string* error) override;
    int read(float* out, int maxFrames) override;
    bool seek(int64_t frame) override;

private:
    static constexpr int kMaxCh = 8;
    bool decodePacket(size_t i);
    int decodeElement(int chIndex, int channels);   // <0 erro
    bool riceDecompress(int32_t* out, int n, int bps, int historyMult);
    uint32_t decodeScalar(int k, int bps);

    Source* src_ = nullptr;
    Mp4Demuxer mp4_;
    std::vector<Mp4Demuxer::Sample> packets_;
    // cookie
    uint32_t maxFrame_ = 4096;
    int sampleSize_ = 16, historyMult_ = 40, initialHistory_ = 10, riceLimit_ = 14, nch_ = 2;

    BitBuf gb_;
    std::vector<uint8_t> pkt_;
    std::vector<int32_t> buf_[kMaxCh], err_[2], extra_[2];
    int nbSamples_ = 0;
    std::vector<float> pcm_;
    double timeScale_ = 1.0;
    int64_t skip_ = 0, end_ = 0, pos_ = 0, pcmStart_ = 0;
    int pcmLen_ = 0;
    size_t next_ = 0;
};

} // namespace pm
