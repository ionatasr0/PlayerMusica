// PlayerMusica — Opus em Ogg (RFC 7845) ou WebM/Matroska: cabeçalho OpusHead, multistream, pré-skip e ganho de saída.
#pragma once
#include "OggAudioDecoder.h"
#include "opus/OpusStream.h"
#include <memory>

namespace pm {

class OpusDecoder final : public OggAudioDecoder {
public:
    bool open(Source* src, std::string* error) override;
    static bool isOpusHeader(const std::vector<uint8_t>& p) { return p.size() >= 19 && memcmp(p.data(), "OpusHead", 8) == 0; }

    static int packetSamples(const uint8_t* d, size_t len);

private:
    bool parseHead(const std::vector<uint8_t>& head, std::string* error);
    void decodeAudioPacket(const std::vector<uint8_t>& pkt) override;
    void resetCodec() override;
    int64_t scanFrame(const std::vector<uint8_t>& head) override { return packetSamples(head.data(), head.size()); }

    std::vector<std::unique_ptr<OpusStream>> streams_;
    int coupled_ = 0;
    std::vector<int> mapping_;      // canal de saída (ordem WAV) → canal decodificado (255 = mudo)
    float gain_ = 1.f;
    std::vector<float> tmp_;
    int lastDuration_ = 960;
};

} // namespace pm
