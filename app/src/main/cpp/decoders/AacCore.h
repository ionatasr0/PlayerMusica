// PlayerMusica — núcleo AAC-LC (ISO/IEC 14496-3), escrito do zero.
// Decodifica raw_data_blocks em PCM float. O contêiner (MP4 ou ADTS) fica fora.
#pragma once
#include "../dsp/Bits.h"
#include "../dsp/Mdct.h"
#include "AacSbr.h"
#include <memory>
#include <string>
#include <vector>

namespace pm {

class AacCore {
public:
    AacCore();
    // AudioSpecificConfig (do esds) ou campos do cabeçalho ADTS.
    bool configure(const uint8_t* asc, size_t len, std::string* error);
    bool configure(int objectType, int rateIndex, int channelConfig, std::string* error);

    // Taxa, canais e tamanho de quadro da saída (com SBR: 2× a taxa e 2048 amostras).
    int sampleRate() const { return sbrOn_ ? 2 * rate_ : rate_; }
    int coreRate() const { return rate_; }
    int coreChannels() const { return (int)outMap_.size(); }
    int channels() const { return outChannels_; }
    int frameLength() const { return sbrOn_ ? 2048 : 1024; }
    bool sbrSignaled() const { return sbr_; }       // explícito no AudioSpecificConfig
    bool psSignaled() const { return psSig_; }
    // Liga o SBR (HE-AAC). ps: num fluxo mono, a saída vira estéreo (HE-AAC v2).
    void enableSbr(bool on, bool ps);
    bool sbrEnabled() const { return sbrOn_; }
    bool sbrSeen() const { return sbrSeen_; }        // algum FIL trouxe dados SBR
    bool psSeen() const;

    // Decodifica um bloco; out recebe frameLength() × channels() floats intercalados.
    // Retorna false se o bloco estiver corrompido (out recebe silêncio).
    bool decode(const uint8_t* data, size_t len, float* out);
    uint32_t noiseState() const { return rng_; }
    void restoreNoise(uint32_t state) { rng_ = state; }
    void reset();   // zera a sobreposição (após seek)

    static const int kRates[13];
    size_t lastSbrFilBit = 0;    // diagnóstico (testes): posição do último FIL com SBR

private:
    enum { ONLY_LONG = 0, LONG_START = 1, EIGHT_SHORT = 2, LONG_STOP = 3 };
    enum { ZERO_HCB = 0, ESC_HCB = 11, NOISE_HCB = 13, INTENSITY_HCB2 = 14, INTENSITY_HCB = 15 };

    struct Ics {
        int windowSequence = 0, windowShape = 0, maxSfb = 0;
        int numWindows = 1, numGroups = 1, groupLen[8] = {1};
        int numSwb = 0;
        const int16_t* swb = nullptr;
    };
    struct Tns {
        bool present = false;
        int nFilt[8] = {};
        int length[8][4] = {}, order[8][4] = {}, direction[8][4] = {};
        float coef[8][4][32] = {};
    };
    struct Channel {
        Ics ics;
        uint8_t cb[8][64] = {};
        int sf[8][64] = {};
        Tns tns;
        float spec[1024] = {};
        float overlap[1024] = {};
        int prevShape = 0;
    };

    bool readIcsInfo(BitBuf& br, Ics& ics);
    bool decodeIcs(BitBuf& br, Channel& ch, bool commonWindow);
    bool readSpectral(BitBuf& br, Channel& ch, const int* pulsePos, const int* pulseAmp, int numPulse);
    void applyMs(Channel& l, Channel& r, const uint8_t msUsed[8][64], int msPresent);
    void applyIntensity(Channel& l, Channel& r, const uint8_t msUsed[8][64], int msPresent);
    void applyTns(Channel& ch);
    void filterbank(Channel& ch, float* out, int stride);
    bool skipPce(BitBuf& br);

    int rate_ = 0, rateIndex_ = 0, channelConfig_ = 0, outChannels_ = 0, objectType_ = 0;
    bool sbr_ = false, psSig_ = false, sbrOn_ = false, sbrSeen_ = false, psOut_ = false;
    std::vector<int> layout_;                      // tipo de cada elemento esperado (0 SCE, 1 CPE, 3 LFE)
    std::vector<std::unique_ptr<AacSbr>> sbrUnit_; // um por elemento
    std::vector<float> coreBuf_;                   // saída do núcleo por canal (1024 cada) quando há SBR
    std::vector<Channel> ch_;
    std::vector<int> outMap_;        // canal decodificado → posição na saída (ordem WAV)
    Huffman hcb_[12];
    float pow43_[8192];
    uint32_t rng_ = 0x1f2e3d4c;
    Imdct imdctLong_, imdctShort_;
    float sineLong_[1024], sineShort_[128], kbdLong_[1024], kbdShort_[128];
    float buf_[2048], tmp_[256];
};

} // namespace pm
