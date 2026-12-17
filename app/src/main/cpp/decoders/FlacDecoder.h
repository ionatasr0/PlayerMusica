#pragma once
#include "../engine/Decoder.h"
#include <vector>

namespace pm {

// Leitor de bits MSB-first sobre uma Source, com cache de 64 bits.
class BitReader {
public:
    void reset(Source* src, int64_t pos);
    uint32_t bits(int n);            // n <= 32
    int32_t sbits(int n);            // com sinal (complemento de 2)
    uint32_t unary();                // conta zeros até o próximo 1
    void alignByte() { int r = cacheBits_ & 7; cache_ <<= r; cacheBits_ -= r; }
    bool aligned() const { return (cacheBits_ & 7) == 0; }
    int64_t bytePos() const { return srcPos_ - bufLen_ + bufPos_ - cacheBits_ / 8; }
    bool eof() const { return eof_ && cacheBits_ <= padBits_; }
    bool overrun() const { return padBits_ > cacheBits_; }  // consumiu além do fim

private:
    void refill();
    Source* src_ = nullptr;
    uint8_t buf_[16384];
    int bufLen_ = 0, bufPos_ = 0;
    int64_t srcPos_ = 0;   // posição na fonte após o fim de buf_
    uint64_t cache_ = 0;
    int cacheBits_ = 0;
    int padBits_ = 0;      // bits de preenchimento (zeros) no fim do cache
    bool eof_ = false;
};

// Decoder FLAC nativo escrito do zero.
class FlacDecoder final : public Decoder {
public:
    bool open(Source* src, std::string* error) override;
    int read(float* out, int maxFrames) override;
    bool seek(int64_t frame) override;

private:
    struct FrameHeader {
        int blockSize, sampleRate, channelMode, bps;
        int64_t firstSample;
    };
    bool parseHeaderAt(int64_t pos, FrameHeader* h, int* headerLen);
    bool findFrame(int64_t from, int64_t limit, int64_t* pos, FrameHeader* h);
    bool decodeFrame();               // decodifica o próximo frame para pcm_
    bool decodeSubframe(int ch, int bps, int blockSize);
    bool decodeResidual(int32_t* dst, int order, int blockSize);

    Source* src_ = nullptr;
    BitReader br_;
    int minBlock_ = 0, maxBlock_ = 0, streamBps_ = 0;
    int64_t firstFrameOffset_ = 0;
    std::vector<int32_t> ch_[8];
    std::vector<float> pcm_;          // frame atual intercalado
    int pcmFrames_ = 0, pcmPos_ = 0;
    int64_t pcmFirstSample_ = 0;
    int64_t discard_ = 0;             // amostras a descartar após seek
    bool ended_ = false;
};

} // namespace pm
