#pragma once
#include "../engine/Decoder.h"
#include <vector>

namespace pm {

// Decoder MP3 (MPEG-1/2/2.5 Layer III) escrito do zero.
// - índice de frames construído na abertura → duração e seek com precisão de amostra
// - gapless via tag LAME/Xing (encoder delay/padding)
class Mp3Decoder final : public Decoder {
public:
    Mp3Decoder();
    bool open(Source* src, std::string* error) override;
    int read(float* out, int maxFrames) override;
    bool seek(int64_t frame) override;

    struct Header {
        int lsf = 0;          // 0 = MPEG-1, 1 = MPEG-2/2.5
        int mpeg25 = 0;
        int bitrate = 0;      // kbps
        int sampleRate = 0;
        int srIndex = 0;      // 0..8 (tabelas de bandas)
        int padding = 0, mode = 0, modeExt = 0, crc = 0;
        int frameLen = 0, spf = 0, channels = 0;
    };
    static bool parseHeader(uint32_t h, Header* out);

    struct Granule {
        int part23 = 0, bigValues = 0, globalGain = 0, sfCompress = 0;
        int winSwitch = 0, blockType = 0, mixed = 0;
        int table[3] = {0, 0, 0}, subGain[3] = {0, 0, 0};
        int region0 = 0, region1 = 0, preflag = 0, sfScale = 0, count1Table = 0;
    };

private:
    bool decodeFrame(int64_t index, float* pcm);   // spf frames intercalados
    void decodeGranule(const uint8_t* data, int dataBits, int* bitPos, int gr, float* pcm, int pcmStride);
    int readScalefactors(const uint8_t* d, int* pos, int gr, int ch);
    void huffmanDecode(const uint8_t* d, int* pos, int end, int gr, int ch);
    void requantize(int gr, int ch);
    void stereo(int gr);
    void reorder(int gr, int ch);
    void antialias(int gr, int ch);
    void hybrid(int gr, int ch);
    void synthesis(int ch, float* pcm, int stride);
    void resetState();

    Source* src_ = nullptr;
    Header first_;
    std::vector<int64_t> offsets_;   // offset de cada frame de áudio
    int64_t skipStart_ = 0, endDecoded_ = 0, minDecoded_ = 0;
    int64_t curFrame_ = 0;
    std::vector<float> pcm_;
    int pcmPos_ = 0, pcmEnd_ = 0;

    // estado por frame
    Header hdr_;
    int mainDataBegin_ = 0;
    int scfsi_[2][4] = {};
    Granule gr_[2][2];
    std::vector<uint8_t> res_;       // reservatório de bits
    std::vector<uint8_t> frameBuf_;

    // estado por granule/canal
    int sfL_[2][22] = {};            // fatores de escala longos
    int sfS_[2][13][3] = {};         // curtos [sfb][janela]
    int isIllegalL_[22] = {}, isIllegalS_[13] = {};
    int lsfIntensityScale_ = 0;
    int ix_[2][576 + 4] = {};
    int nonzero_[2] = {};
    float xr_[2][576] = {};
    float overlap_[2][32][18] = {};
    float v_[2][1024] = {};
    int vOff_[2] = {};
};

} // namespace pm
