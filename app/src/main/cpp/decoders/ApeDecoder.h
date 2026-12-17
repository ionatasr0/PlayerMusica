// PlayerMusica — Monkey's Audio (APE) 3.93+ escrito para o PlayerMusica.
// Algoritmos transcritos do formato (ver README: referências).
#pragma once
#include "../engine/Decoder.h"
#include <vector>

namespace pm {

class ApeDecoder final : public Decoder {
public:
    bool open(Source* src, std::string* error) override;
    int read(float* out, int maxFrames) override;
    bool seek(int64_t frame) override;

private:
    static constexpr int kHistory = 512, kPredSize = 50, kLevels = 3;

    struct Filter {
        std::vector<int16_t> buf;   // coeficientes + histórico
        int order = 0, fracbits = 0;
        int delay = 0, adapt = 0;   // índices em buf
        uint32_t avg = 0;
        void reset(int ord, int fb);
    };
    struct Pred64 {
        int64_t hist[kHistory + kPredSize];
        int buf = 0;
        int64_t lastA[2], filterA[2], filterB[2];
        uint64_t coeffsA[2][4], coeffsB[2][5];
    };
    struct Pred32 {
        int32_t hist[kHistory + kPredSize];
        int buf = 0;
        int32_t lastA[2], filterA[2];
        uint32_t coeffsA[2][4];
    };
    struct Rice { uint32_t k, ksum; };

    bool decodeFrame(int idx);                 // preenche out_[ch], outBlocks_
    bool unpack(int nblocks, int interim);
    // entropia
    void rcStart();
    void rcNormalize();
    uint32_t rcCulFreq(uint32_t tot);
    uint32_t rcCulShift(int shift);
    void rcUpdate(uint32_t syF, uint32_t ltF);
    uint32_t rcBits(int n);
    int rcSymbol(const uint16_t* counts, const uint16_t* diff);
    int32_t value3900(Rice& r);
    int32_t value3990(Rice& r);
    // reconstrução
    void applyFilters(int32_t* d, int ch, int n, int interim);
    void applyFilter(Filter& f, int32_t* d, int n, int interim);
    void predictor3950Stereo(int n, int interim);
    void predictor3950Mono(int n, int interim);
    void predictor3930(int32_t* d, int n, int filter, int delayA);
    uint32_t frameCrc(int n) const;

    Source* src_ = nullptr;
    int version_ = 0, level_ = 0, fset_ = 0, bps_ = 16, nch_ = 2, rate_ = 0;
    uint32_t blocksPerFrame_ = 0, finalBlocks_ = 0, totalFrames_ = 0;
    std::vector<int64_t> framePos_;            // posição absoluta de cada quadro
    int64_t dataEnd_ = 0;

    // quadro atual
    std::vector<uint8_t> data_;
    size_t ptr_ = 0, end_ = 0;
    bool err_ = false;
    uint32_t crc_ = 0, frameFlags_ = 0;
    uint32_t rcLow_ = 0, rcRange_ = 0, rcHelp_ = 0, rcBuffer_ = 0;
    Rice riceX_{}, riceY_{};
    Filter filters_[kLevels][2];
    Pred64 p64_{};
    Pred32 p32_{};
    size_t bodyStart_ = 0;
    int lastInterim_ = 0;

    std::vector<int32_t> dec_[2];
    int outBlocks_ = 0, outPos_ = 0, curFrame_ = -1;
    int64_t discard_ = 0;
};

} // namespace pm
