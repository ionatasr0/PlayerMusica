// PlayerMusica — SBR (Spectral Band Replication, ISO/IEC 14496-3 4.6.18) do HE-AAC,
// escrito do zero a partir da norma. Um AacSbr por elemento SCE/CPE.
#pragma once
#include "../dsp/Bits.h"
#include <cstdint>
#include <memory>

namespace pm {

class AacPs;

class AacSbr {
public:
    // outRate: taxa de saída (o dobro da taxa do núcleo AAC).
    AacSbr(int outRate, bool cpe);
    ~AacSbr();

    // Lê sbr_extension_data de um elemento FIL (tipo 13 ou 14). br está logo após o
    // nibble do tipo; bits = bits restantes no FIL. O chamador reposiciona br depois.
    void parse(BitBuf& br, int bits, bool crc);

    // in[c]: 1024 amostras do núcleo (escala ±1); out[c]: 2048 amostras com passo stride.
    // Com estéreo paramétrico num SCE, outCh = 2 e out[1] recebe o canal direito.
    void apply(const float* const* in, float* const* out, int outCh, int stride);

    // Estéreo paramétrico: habilita a leitura da extensão PS (só em SCE).
    void enablePs(bool on);
    bool psSeen() const { return psSeen_; }
    bool active() const { return start_; }
    void flush();    // após seek: zera os bancos de filtros e o estado entre quadros

private:
    struct Ch;
    bool readHeader(BitBuf& br);
    bool makeTables();
    bool makeMaster();
    bool makePatches();
    void makeLimiter();
    bool readData(BitBuf& br, int bitsAvail);
    bool readGrid(BitBuf& br, Ch& c);
    void copyGrid(Ch& dst, const Ch& src);
    void readDtdf(BitBuf& br, Ch& c);
    void readInvf(BitBuf& br, Ch& c);
    bool readEnvelope(BitBuf& br, Ch& c, int ch);
    bool readNoise(BitBuf& br, Ch& c, int ch);
    void turnOff();
    void dequant();
    void analysis(const float* in, Ch& c);
    void lfGen(Ch& c);
    void inverseFilter();
    void chirp(Ch& c);
    bool hfGen(Ch& c);
    bool mapping(Ch& c);
    void envEstimate(Ch& c);
    void gainCalc(Ch& c);
    void hfAssemble(Ch& c);
    void xGen(Ch& c, int ch);
    void synthesis(int ch, float* out, int stride);

    const int rate_;
    const bool cpe_;
    std::unique_ptr<Ch> ch_[2];
    std::unique_ptr<AacPs> ps_;
    bool psEnabled_ = false, psSeen_ = false, psFrame_ = false;

    // cabeçalho
    bool start_ = false, reset_ = false, ready_ = false, kxmPushed_ = false;
    int ampResHeader_ = 0;
    int spec_[6];          // start, stop, xover, freqScale, alterScale, noiseBands
    int limiterBands_ = 2, limiterGains_ = 2, interpolFreq_ = 1, smoothingMode_ = 1;
    int coupling_ = 0;

    // tabelas de frequência
    int k_[3] = {}, nMaster_ = 0, fMaster_[49] = {};
    int n_[2] = {}, fHigh_[49] = {}, fLow_[25] = {};
    int nQ_ = 1, fNoise_[6] = {};
    int numPatches_ = 0, patchNum_[6] = {}, patchStart_[6] = {};
    int nLim_ = 0, fLim_[30] = {};
    int kx_[2] = {32, 32}, m_[2] = {0, 0};

    // trabalho por quadro
    float xLow_[32][40][2];
    float xHigh_[64][40][2];
    float alpha0_[64][2], alpha1_[64][2];
    float eOrig_[7][48], qMapped_[7][48], eCurr_[7][48];
    uint8_t sMapped_[7][48];
    float qM_[7][48], sM_[7][48], gain_[7][48];
    float X_[2][38][64][2];     // entrada da síntese, por canal
};

} // namespace pm
