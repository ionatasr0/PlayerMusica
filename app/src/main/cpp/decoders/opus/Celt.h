// PlayerMusica — decodificador CELT (camada de música do Opus, RFC 6716 §4.3), em float.
#pragma once
#include "RangeDecoder.h"
#include "../../dsp/Mdct.h"
#include <cstdint>

namespace pm {

class CeltDecoder {
public:
    CeltDecoder();
    void init(int channels);           // canais de saída (1 ou 2)
    void reset();
    // Decodifica um quadro de `frameSize` amostras (120/240/480/960, a 48 kHz).
    // `C` = canais do fluxo; bandas [start, end). pcm recebe frameSize × channels (intercalado).
    // len <= 1 → quadro perdido (silêncio com o decaimento natural).
    void decode(RangeDecoder& ec, int len, float* pcm, int frameSize, int C, int start, int end);
    uint32_t rng = 0;

private:
    static constexpr int kNbBands = 21, kOverlap = 120, kShort = 120, kMaxLM = 3, kDecBuf = 2048;
    struct BandCtx;
    struct SplitCtx { int inv, imid, iside, delta, itheta, qalloc; };

    int computeAllocation(int start, int end, const int* offsets, const int* cap, int allocTrim, int* intensity,
                          int* dualStereo, int32_t total, int32_t* balance, int* pulses, int* ebits, int* finePriority,
                          int C, int LM, RangeDecoder& ec);
    void quantAllBands(int start, int end, float* X, float* Y, uint8_t* collapse, int* pulses, int shortBlocks,
                       int spread, int dualStereo, int intensity, int* tfRes, int32_t totalBits, int32_t balance,
                       RangeDecoder& ec, int LM, int codedBands);
    unsigned quantBand(BandCtx& ctx, float* X, int N, int b, int B, float* lowband, int LM, float* lowbandOut,
                       float gain, float* scratch, int fill);
    unsigned quantBandStereo(BandCtx& ctx, float* X, float* Y, int N, int b, int B, float* lowband, int LM,
                             float* lowbandOut, float* scratch, int fill);
    unsigned quantPartition(BandCtx& ctx, float* X, int N, int b, int B, float* lowband, int LM, float gain, int fill);
    void computeTheta(BandCtx& ctx, SplitCtx& s, float* X, float* Y, int N, int* b, int B, int B0, int LM, int stereo, int* fill);
    unsigned algUnquant(float* X, int N, int K, int spread, int B, RangeDecoder& ec, float gain);
    void mdctBackward(const float* in, int stride, int n2, float* out);

    int CC_ = 2;
    float mem_[2][kDecBuf + kOverlap];
    float oldBandE_[2 * kNbBands], oldLogE_[2 * kNbBands], oldLogE2_[2 * kNbBands], background_[2 * kNbBands];
    float preemph_[2] = {0, 0};
    int pfPeriod_ = 0, pfPeriodOld_ = 0, pfTapset_ = 0, pfTapsetOld_ = 0;
    float pfGain_ = 0, pfGainOld_ = 0;
    Imdct imdct_[4];
    float window_[kOverlap];
};

} // namespace pm
