#pragma once
#include "../engine/Decoder.h"
#include <vector>

namespace pm {

// Decoder WAV/RIFF/RF64 próprio: PCM 8/16/24/32 bits, float 32/64, A-law, µ-law.
class WavDecoder final : public Decoder {
public:
    bool open(Source* src, std::string* error) override;
    int read(float* out, int maxFrames) override;
    bool seek(int64_t frame) override;

private:
    enum Kind { Pcm, Float, ALaw, MuLaw };
    Source* src_ = nullptr;
    Kind kind_ = Pcm;
    int bytesPerSample_ = 2;
    int blockAlign_ = 0;
    int64_t dataStart_ = 0, dataSize_ = 0, framePos_ = 0;
    std::vector<uint8_t> raw_;
};

} // namespace pm
