// PlayerMusica — estéreo paramétrico (HE-AAC v2, ISO/IEC 14496-3 8.6.4), escrito do zero.
// Trabalha no domínio QMF do SBR: recebe o canal mono e devolve esquerdo e direito.
#pragma once
#include "../dsp/Bits.h"
#include <cstdint>

namespace pm {

class AacPs {
public:
    AacPs();
    // Lê ps_data; bits = bits disponíveis na extensão. false se inválido.
    bool parse(BitBuf& br, int bits);
    // L entra mono (38 intervalos × 64 bandas QMF, complexo) e sai esquerdo; R sai direito.
    // top = última banda QMF com conteúdo (kx + M).
    void apply(float L[38][64][2], float R[38][64][2], int top);
    void applyDefault(float L[38][64][2], float R[38][64][2], int top) { apply(L, R, top); }
    void flush();

private:
    static constexpr int kMaxEnv = 5, kMaxPar = 34, kMaxSsb = 91, kMaxAp = 50;
    static constexpr int kSlots = 32, kMaxDelay = 14, kLinks = 3, kMaxApDelay = 5;

    void hybridAnalysis(float L[38][64][2], bool is34);
    void hybridSynthesis(float out[38][64][2], float in[kMaxSsb][32][2], bool is34);
    void decorrelation(bool is34);
    void stereoProcessing(bool is34);

    // parâmetros do fluxo
    bool start_ = false;
    int enableIid_ = 0, iidQuant_ = 0, nrIid_ = 0, nrIpdopd_ = 0;
    int enableIcc_ = 0, iccMode_ = 0, nrIcc_ = 0, enableExt_ = 0;
    int frameClass_ = 0, numEnvOld_ = 0, numEnv_ = 0, enableIpdopd_ = 0;
    int border_[kMaxEnv + 1] = {};
    int8_t iid_[kMaxEnv][kMaxPar] = {}, icc_[kMaxEnv][kMaxPar] = {};
    int8_t ipd_[kMaxEnv][kMaxPar] = {}, opd_[kMaxEnv][kMaxPar] = {};
    int is34_ = 0, is34Old_ = 0;

    // estado do processamento
    float inBuf_[5][44][2] = {};
    float delay_[kMaxSsb][kSlots + kMaxDelay][2] = {};
    float apDelay_[kMaxAp][kLinks][kSlots + kMaxApDelay][2] = {};
    float peakDecayNrg_[34] = {}, powerSmooth_[34] = {}, peakDecayDiffSmooth_[34] = {};
    float H11_[2][kMaxEnv + 1][kMaxPar] = {}, H12_[2][kMaxEnv + 1][kMaxPar] = {};
    float H21_[2][kMaxEnv + 1][kMaxPar] = {}, H22_[2][kMaxEnv + 1][kMaxPar] = {};
    float Lbuf_[kMaxSsb][32][2] = {}, Rbuf_[kMaxSsb][32][2] = {};
    int8_t opdHist_[kMaxPar] = {}, ipdHist_[kMaxPar] = {};
};

} // namespace pm
