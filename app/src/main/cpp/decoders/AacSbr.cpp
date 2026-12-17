#include "AacSbr.h"
#include "AacPs.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <vector>

namespace pm {

namespace {
struct HuffCode { uint32_t code; int len; int sym; };
struct HuffBook { const HuffCode* codes; int n; };
#include "sbr_tables.inc"

constexpr int kSymBias = 64;   // os símbolos são deltas com sinal; Huffman devolve -1 para erro

struct Tables {
    Huffman book[10];
    float window[640];
    // análise: W(k) = Σ u(n)·2·exp(iπ(k+½)(2n−½)/64)
    float anaCos[32][64], anaSin[32][64];
    // síntese: v(n) = Σ (1/64)·Re{X(k)·exp(iπ(k+½)(2n−255)/128)}
    float synCos[128][64], synSin[128][64];
    Tables() {
        for (int b = 0; b < 10; b++) {
            std::vector<Huffman::Code> codes;
            for (int i = 0; i < kSbrHuffBooks[b].n; i++) {
                const HuffCode& c = kSbrHuffBooks[b].codes[i];
                codes.push_back({c.code, c.len, c.sym + kSymBias});
            }
            book[b].build(codes, 9);
        }
        memcpy(window, kSbrQmfWindow, sizeof(window));
        // a tabela de origem traz c(384) e c(512) com o sinal trocado em relação à norma
        window[384] = -window[384];
        window[512] = -window[512];
        for (int k = 0; k < 32; k++)
            for (int n = 0; n < 64; n++) {
                double a = M_PI * (k + 0.5) * (2 * n - 0.5) / 64.0;
                anaCos[k][n] = (float)(2 * std::cos(a));
                anaSin[k][n] = (float)(2 * std::sin(a));
            }
        for (int n = 0; n < 128; n++)
            for (int k = 0; k < 64; k++) {
                double a = M_PI * (k + 0.5) * (2 * n - 255) / 128.0;
                synCos[n][k] = (float)(std::cos(a) / 64);
                synSin[n][k] = (float)(std::sin(a) / 64);
            }
    }
};

const Tables& tables() {
    static const Tables t;
    return t;
}

int huff(BitBuf& br, int book) {
    int v = tables().book[book].decode(br);
    return v < 0 ? INT32_MIN : v - kSymBias;
}

void makeBands(int* bands, int start, int stop, int num) {
    float base = powf((float)stop / start, 1.0f / num);
    float prod = (float)start;
    int previous = start;
    for (int k = 0; k < num - 1; k++) {
        prod *= base;
        int present = (int)lrintf(prod);
        bands[k] = present - previous;
        previous = present;
    }
    bands[num - 1] = stop - previous;
}

constexpr int FIXFIX = 0, FIXVAR = 1, VARFIX = 2, VARVAR = 3;
constexpr int kAdj = 2;          // t_HFAdj
constexpr int kHfGen = 8;        // t_HFGen
}  // namespace

struct AacSbr::Ch {
    int numEnv = 0, numNoise = 0, frameClass = 0, ampRes = 0;
    int freqRes[7] = {};          // [0] = última do quadro anterior
    int tEnv[7] = {}, tQ[3] = {};
    int tEnvOld = 0;
    int eA[2] = {-1, -1};
    int dfEnv[5] = {}, dfNoise[2] = {};
    int invf[2][5] = {};
    int envQ[7][48] = {}, noiseQ[3][5] = {};
    float env[7][48] = {}, noise[3][5] = {};
    int addHarmFlag = 0;
    uint8_t addHarm[48] = {};
    uint8_t sIdx[8][48] = {};
    float bw[5] = {};
    float ana[320] = {};
    float W[2][32][32][2] = {};
    int ypos = 0;
    float Y[2][38][64][2] = {};
    float gTemp[42][48] = {}, qTemp[42][48] = {};
    int indexNoise = 0, indexSine = 0;
    float synth[1280] = {};
};

AacSbr::AacSbr(int outRate, bool cpe) : rate_(outRate), cpe_(cpe) {
    tables();
    ch_[0].reset(new Ch());
    ch_[1].reset(new Ch());
    memset(xLow_, 0, sizeof(xLow_));
    memset(xHigh_, 0, sizeof(xHigh_));
    memset(X_, 0, sizeof(X_));
    turnOff();
}

AacSbr::~AacSbr() = default;

void AacSbr::enablePs(bool on) {
    psEnabled_ = on && !cpe_;
    if (psEnabled_ && !ps_) ps_.reset(new AacPs());
}

void AacSbr::turnOff() {
    start_ = false;
    ready_ = false;
    kx_[1] = 32;
    m_[1] = 0;
    ch_[0]->eA[1] = ch_[1]->eA[1] = -1;
    for (int& s : spec_) s = -1;
}

void AacSbr::flush() {
    for (auto& c : ch_) {
        memset(c->ana, 0, sizeof(c->ana));
        memset(c->W, 0, sizeof(c->W));
        memset(c->Y, 0, sizeof(c->Y));
        memset(c->synth, 0, sizeof(c->synth));
    }
    if (ps_) ps_->flush();
}

// ---------------------------------------------------------------- tabelas

bool AacSbr::makeMaster() {
    int row;
    switch (rate_) {
        case 16000: row = 0; break;
        case 22050: row = 1; break;
        case 24000: row = 2; break;
        case 32000: row = 3; break;
        case 44100: case 48000: case 64000: row = 4; break;
        case 88200: case 96000: row = 5; break;
        default: return false;
    }
    const int startFreq = spec_[0], stopFreq = spec_[1], xover = spec_[2];
    const int freqScale = spec_[3], alterScale = spec_[4];
    unsigned temp = rate_ < 32000 ? 3000 : rate_ < 64000 ? 4000 : 5000;
    int startMin = (int)(((temp << 7) + (rate_ >> 1)) / rate_);
    int stopMin = (int)(((temp << 8) + (rate_ >> 1)) / rate_);
    k_[0] = startMin + kSbrOffset[row][startFreq];
    if (stopFreq < 14) {
        int dk[13];
        makeBands(dk, stopMin, 64, 13);
        std::sort(dk, dk + 13);
        k_[2] = stopMin;
        for (int k = 0; k < stopFreq; k++) k_[2] += dk[k];
    } else if (stopFreq == 14) {
        k_[2] = 2 * k_[0];
    } else {
        k_[2] = 3 * k_[0];
    }
    k_[2] = std::min(64, k_[2]);
    int maxBands = rate_ <= 32000 ? 48 : rate_ == 44100 ? 35 : 32;
    if (k_[2] - k_[0] > maxBands || k_[0] < 1) return false;

    if (!freqScale) {
        int dk = alterScale + 1;
        nMaster_ = ((k_[2] - k_[0] + (dk & 2)) >> dk) << 1;
        if (nMaster_ <= 0 || xover >= nMaster_ || nMaster_ > 48) return false;
        for (int k = 1; k <= nMaster_; k++) fMaster_[k] = dk;
        int k2diff = k_[2] - k_[0] - nMaster_ * dk;
        if (k2diff < 0) {
            fMaster_[1]--;
            fMaster_[2] -= (k2diff < -1);
        } else if (k2diff) {
            fMaster_[nMaster_]++;
        }
        fMaster_[0] = k_[0];
        for (int k = 1; k <= nMaster_; k++) fMaster_[k] += fMaster_[k - 1];
        return true;
    }
    const int halfBands = 7 - freqScale;
    bool twoRegions = 49 * k_[2] > 110 * k_[0];
    k_[1] = twoRegions ? 2 * k_[0] : k_[2];
    int nb0 = (int)lrintf(halfBands * log2f(k_[1] / (float)k_[0])) * 2;
    if (nb0 <= 0 || nb0 > 48) return false;
    int vk0[49];
    makeBands(vk0 + 1, k_[0], k_[1], nb0);
    std::sort(vk0 + 1, vk0 + 1 + nb0);
    int vdk0Max = vk0[nb0];
    vk0[0] = k_[0];
    for (int k = 1; k <= nb0; k++) {
        if (vk0[k] <= 0) return false;
        vk0[k] += vk0[k - 1];
    }
    if (twoRegions) {
        float invwarp = alterScale ? 0.76923076923076923077f : 1.0f;
        int nb1 = (int)lrintf(halfBands * invwarp * log2f(k_[2] / (float)k_[1])) * 2;
        if (nb1 <= 0 || nb0 + nb1 > 48) return false;
        int vk1[49];
        makeBands(vk1 + 1, k_[1], k_[2], nb1);
        int vdk1Min = *std::min_element(vk1 + 1, vk1 + 1 + nb1);
        if (vdk1Min < vdk0Max) {
            std::sort(vk1 + 1, vk1 + 1 + nb1);
            int change = std::min(vdk0Max - vk1[1], (vk1[nb1] - vk1[1]) >> 1);
            vk1[1] += change;
            vk1[nb1] -= change;
        }
        std::sort(vk1 + 1, vk1 + 1 + nb1);
        vk1[0] = k_[1];
        for (int k = 1; k <= nb1; k++) {
            if (vk1[k] <= 0) return false;
            vk1[k] += vk1[k - 1];
        }
        nMaster_ = nb0 + nb1;
        if (xover >= nMaster_) return false;
        memcpy(fMaster_, vk0, sizeof(int) * (nb0 + 1));
        memcpy(fMaster_ + nb0 + 1, vk1 + 1, sizeof(int) * nb1);
    } else {
        nMaster_ = nb0;
        if (xover >= nMaster_) return false;
        memcpy(fMaster_, vk0, sizeof(int) * (nb0 + 1));
    }
    return true;
}

bool AacSbr::makePatches() {
    int lastK = -1, lastMsb = -1, sb = 0;
    int msb = k_[0];
    int usb = kx_[1];
    int goalSb = ((1000 << 11) + (rate_ >> 1)) / rate_;
    numPatches_ = 0;
    int k;
    if (goalSb < kx_[1] + m_[1]) {
        for (k = 0; k < nMaster_ && fMaster_[k] < goalSb; k++) {}
    } else {
        k = nMaster_;
    }
    do {
        int odd = 0;
        if (k == lastK && msb == lastMsb) return false;
        lastK = k;
        lastMsb = msb;
        for (int i = k; i == k || sb > (k_[0] - 1 + msb - odd); i--) {
            if (i < 0) return false;
            sb = fMaster_[i];
            odd = (sb + k_[0]) & 1;
        }
        if (numPatches_ > 5) return false;
        patchNum_[numPatches_] = std::max(sb - usb, 0);
        patchStart_[numPatches_] = k_[0] - odd - patchNum_[numPatches_];
        if (patchNum_[numPatches_] > 0) {
            if (patchStart_[numPatches_] < 0) return false;
            usb = sb;
            msb = sb;
            numPatches_++;
        } else {
            msb = kx_[1];
        }
        if (fMaster_[k] - sb < 3) k = nMaster_;
    } while (sb != kx_[1] + m_[1]);
    if (numPatches_ > 1 && patchNum_[numPatches_ - 1] < 3) numPatches_--;
    return true;
}

void AacSbr::makeLimiter() {
    if (limiterBands_ > 0) {
        static const float warped[3] = {1.32715174233856803909f, 1.18509277094158210129f, 1.11987160404675912501f};
        const float perOct = warped[limiterBands_ - 1];
        int borders[7];
        borders[0] = kx_[1];
        for (int k = 1; k <= numPatches_; k++) borders[k] = borders[k - 1] + patchNum_[k - 1];
        auto isBorder = [&](int v) {
            for (int i = 0; i <= numPatches_; i++) if (borders[i] == v) return true;
            return false;
        };
        memcpy(fLim_, fLow_, sizeof(int) * (n_[0] + 1));
        if (numPatches_ > 1) memcpy(fLim_ + n_[0] + 1, borders + 1, sizeof(int) * (numPatches_ - 1));
        std::sort(fLim_, fLim_ + numPatches_ + n_[0]);
        nLim_ = n_[0] + numPatches_ - 1;
        int* in = fLim_ + 1;
        int* out = fLim_;
        while (out < fLim_ + nLim_) {
            if (*in >= *out * perOct) {
                *++out = *in++;
            } else if (*in == *out || !isBorder(*in)) {
                in++;
                nLim_--;
            } else if (!isBorder(*out)) {
                *out = *in++;
                nLim_--;
            } else {
                *++out = *in++;
            }
        }
    } else {
        fLim_[0] = fLow_[0];
        fLim_[1] = fLow_[n_[0]];
        nLim_ = 1;
    }
}

bool AacSbr::makeTables() {
    if (!makeMaster()) return false;
    const int xover = spec_[2];
    n_[1] = nMaster_ - xover;
    n_[0] = (n_[1] + 1) >> 1;
    memcpy(fHigh_, fMaster_ + xover, sizeof(int) * (n_[1] + 1));
    m_[1] = fHigh_[n_[1]] - fHigh_[0];
    kx_[1] = fHigh_[0];
    if (kx_[1] + m_[1] > 64 || kx_[1] > 32 || m_[1] > 48 || m_[1] <= 0) return false;
    fLow_[0] = fHigh_[0];
    int temp = n_[1] & 1;
    for (int k = 1; k <= n_[0]; k++) fLow_[k] = fHigh_[2 * k - temp];
    nQ_ = std::max(1, (int)lrintf(spec_[5] * log2f(k_[2] / (float)kx_[1])));
    if (nQ_ > 5) { nQ_ = 1; return false; }
    fNoise_[0] = fLow_[0];
    temp = 0;
    for (int k = 1; k <= nQ_; k++) {
        temp += (n_[0] - temp) / (nQ_ + 1 - k);
        fNoise_[k] = fLow_[temp];
    }
    if (!makePatches()) return false;
    makeLimiter();
    ch_[0]->indexNoise = ch_[1]->indexNoise = 0;
    return true;
}

// ---------------------------------------------------------------- leitura

bool AacSbr::readHeader(BitBuf& br) {
    int old[6];
    memcpy(old, spec_, sizeof(old));
    const int oldLimiter = limiterBands_;
    start_ = true;
    ready_ = false;
    ampResHeader_ = br.get1();
    spec_[0] = (int)br.get(4);
    spec_[1] = (int)br.get(4);
    spec_[2] = (int)br.get(3);
    br.get(2);
    int extra1 = br.get1(), extra2 = br.get1();
    if (extra1) {
        spec_[3] = (int)br.get(2);
        spec_[4] = br.get1();
        spec_[5] = (int)br.get(2);
    } else {
        spec_[3] = 2;
        spec_[4] = 1;
        spec_[5] = 2;
    }
    if (memcmp(old, spec_, sizeof(old))) reset_ = true;
    if (extra2) {
        limiterBands_ = (int)br.get(2);
        limiterGains_ = (int)br.get(2);
        interpolFreq_ = br.get1();
        smoothingMode_ = br.get1();
    } else {
        limiterBands_ = 2;
        limiterGains_ = 2;
        interpolFreq_ = 1;
        smoothingMode_ = 1;
    }
    if (limiterBands_ != oldLimiter && !reset_) makeLimiter();
    return true;
}

bool AacSbr::readGrid(BitBuf& br, Ch& c) {
    static const int ceilLog2[6] = {0, 1, 2, 2, 3, 3};
    int pointer = 0;
    int trail = 16;
    const int oldNumEnv = c.numEnv;
    c.freqRes[0] = c.freqRes[c.numEnv];
    c.ampRes = ampResHeader_;
    c.tEnvOld = c.tEnv[oldNumEnv];
    int cls = (int)br.get(2);
    switch (cls) {
        case FIXFIX: {
            int ne = 1 << br.get(2);
            if (ne > 5) return false;
            c.numEnv = ne;
            if (ne == 1) c.ampRes = 0;
            c.tEnv[0] = 0;
            c.tEnv[ne] = trail;
            int step = (trail + (ne >> 1)) / ne;
            for (int i = 0; i < ne - 1; i++) c.tEnv[i + 1] = c.tEnv[i] + step;
            c.freqRes[1] = br.get1();
            for (int i = 1; i < ne; i++) c.freqRes[i + 1] = c.freqRes[1];
            break;
        }
        case FIXVAR: {
            trail += (int)br.get(2);
            int nrt = (int)br.get(2);
            c.numEnv = nrt + 1;
            c.tEnv[0] = 0;
            c.tEnv[c.numEnv] = trail;
            for (int i = 0; i < nrt; i++)
                c.tEnv[c.numEnv - 1 - i] = c.tEnv[c.numEnv - i] - 2 * (int)br.get(2) - 2;
            pointer = (int)br.get(ceilLog2[c.numEnv]);
            for (int i = 0; i < c.numEnv; i++) c.freqRes[c.numEnv - i] = br.get1();
            break;
        }
        case VARFIX: {
            c.tEnv[0] = (int)br.get(2);
            int nrl = (int)br.get(2);
            c.numEnv = nrl + 1;
            c.tEnv[c.numEnv] = trail;
            for (int i = 0; i < nrl; i++) c.tEnv[i + 1] = c.tEnv[i] + 2 * (int)br.get(2) + 2;
            pointer = (int)br.get(ceilLog2[c.numEnv]);
            for (int i = 0; i < c.numEnv; i++) c.freqRes[i + 1] = br.get1();
            break;
        }
        default: {
            c.tEnv[0] = (int)br.get(2);
            trail += (int)br.get(2);
            int nrl = (int)br.get(2), nrt = (int)br.get(2);
            int ne = nrl + nrt + 1;
            if (ne > 5) return false;
            c.numEnv = ne;
            c.tEnv[ne] = trail;
            for (int i = 0; i < nrl; i++) c.tEnv[i + 1] = c.tEnv[i] + 2 * (int)br.get(2) + 2;
            for (int i = 0; i < nrt; i++) c.tEnv[ne - 1 - i] = c.tEnv[ne - i] - 2 * (int)br.get(2) - 2;
            pointer = (int)br.get(ceilLog2[ne]);
            for (int i = 0; i < ne; i++) c.freqRes[i + 1] = br.get1();
            break;
        }
    }
    c.frameClass = cls;
    if (pointer > c.numEnv + 1) return false;
    for (int i = 1; i <= c.numEnv; i++)
        if (c.tEnv[i - 1] >= c.tEnv[i]) return false;
    if (c.tEnv[0] < 0) return false;
    c.numNoise = (c.numEnv > 1) + 1;
    c.tQ[0] = c.tEnv[0];
    c.tQ[c.numNoise] = c.tEnv[c.numEnv];
    if (c.numNoise > 1) {
        int idx;
        if (cls == FIXFIX) idx = c.numEnv >> 1;
        else if (cls & 1) idx = c.numEnv - std::max(pointer - 1, 1);
        else idx = !pointer ? 1 : pointer == 1 ? c.numEnv - 1 : pointer - 1;
        if (idx < 0 || idx > c.numEnv) return false;
        c.tQ[1] = c.tEnv[idx];
    }
    c.eA[0] = -(c.eA[1] != oldNumEnv);
    c.eA[1] = -1;
    if ((cls & 1) && pointer) c.eA[1] = c.numEnv + 1 - pointer;
    else if (cls == VARFIX && pointer > 1) c.eA[1] = pointer - 1;
    return true;
}

void AacSbr::copyGrid(Ch& dst, const Ch& src) {
    dst.freqRes[0] = dst.freqRes[dst.numEnv];
    dst.tEnvOld = dst.tEnv[dst.numEnv];
    dst.eA[0] = -(dst.eA[1] != dst.numEnv);
    memcpy(dst.freqRes + 1, src.freqRes + 1, sizeof(dst.freqRes) - sizeof(int));
    memcpy(dst.tEnv, src.tEnv, sizeof(dst.tEnv));
    memcpy(dst.tQ, src.tQ, sizeof(dst.tQ));
    dst.numEnv = src.numEnv;
    dst.ampRes = src.ampRes;
    dst.numNoise = src.numNoise;
    dst.frameClass = src.frameClass;
    dst.eA[1] = src.eA[1];
}

void AacSbr::readDtdf(BitBuf& br, Ch& c) {
    for (int i = 0; i < c.numEnv; i++) c.dfEnv[i] = br.get1();
    for (int i = 0; i < c.numNoise; i++) c.dfNoise[i] = br.get1();
}

void AacSbr::readInvf(BitBuf& br, Ch& c) {
    memcpy(c.invf[1], c.invf[0], sizeof(c.invf[0]));
    for (int i = 0; i < nQ_; i++) c.invf[0][i] = (int)br.get(2);
}

bool AacSbr::readEnvelope(BitBuf& br, Ch& c, int ch) {
    const bool bal = coupling_ && ch;
    const int delta = bal ? 2 : 1;
    const int odd = n_[1] & 1;
    int bits, tBook, fBook;
    if (bal) {
        bits = c.ampRes ? 5 : 6;
        tBook = c.ampRes ? 6 : 2;
        fBook = c.ampRes ? 7 : 3;
    } else {
        bits = c.ampRes ? 6 : 7;
        tBook = c.ampRes ? 4 : 0;
        fBook = c.ampRes ? 5 : 1;
    }
    for (int i = 0; i < c.numEnv; i++) {
        const int res = c.freqRes[i + 1];
        const int nb = n_[res];
        int* cur = c.envQ[i + 1];
        const int* prev = c.envQ[i];
        if (c.dfEnv[i]) {
            for (int j = 0; j < nb; j++) {
                int k;
                if (res == c.freqRes[i]) k = j;
                else if (res) k = (j + odd) >> 1;
                else k = j ? 2 * j - odd : 0;
                int d = huff(br, tBook);
                if (d == INT32_MIN) return false;
                cur[j] = prev[k] + delta * d;
                if ((unsigned)cur[j] > 127u) return false;
            }
        } else {
            cur[0] = delta * (int)br.get(bits);
            for (int j = 1; j < nb; j++) {
                int d = huff(br, fBook);
                if (d == INT32_MIN) return false;
                cur[j] = cur[j - 1] + delta * d;
                if ((unsigned)cur[j] > 127u) return false;
            }
        }
    }
    memcpy(c.envQ[0], c.envQ[c.numEnv], sizeof(c.envQ[0]));
    return true;
}

bool AacSbr::readNoise(BitBuf& br, Ch& c, int ch) {
    const bool bal = coupling_ && ch;
    const int delta = bal ? 2 : 1;
    const int tBook = bal ? 9 : 8, fBook = bal ? 7 : 5;
    for (int i = 0; i < c.numNoise; i++) {
        int* cur = c.noiseQ[i + 1];
        if (c.dfNoise[i]) {
            for (int j = 0; j < nQ_; j++) {
                int d = huff(br, tBook);
                if (d == INT32_MIN) return false;
                cur[j] = c.noiseQ[i][j] + delta * d;
                if ((unsigned)cur[j] > 30u) return false;
            }
        } else {
            cur[0] = delta * (int)br.get(5);
            for (int j = 1; j < nQ_; j++) {
                int d = huff(br, fBook);
                if (d == INT32_MIN) return false;
                cur[j] = cur[j - 1] + delta * d;
                if ((unsigned)cur[j] > 30u) return false;
            }
        }
    }
    memcpy(c.noiseQ[0], c.noiseQ[c.numNoise], sizeof(c.noiseQ[0]));
    return true;
}

bool AacSbr::readData(BitBuf& br, int bitsAvail) {
    const size_t p0 = br.pos();
    Ch& a = *ch_[0];
    Ch& b = *ch_[1];
    ready_ = true;
    auto harmonics = [&](Ch& c) {
        c.addHarmFlag = br.get1();
        if (c.addHarmFlag)
            for (int i = 0; i < n_[1]; i++) c.addHarm[i] = (uint8_t)br.get1();
    };
    if (!cpe_) {
        if (br.get1()) br.get(4);
        if (!readGrid(br, a)) return false;
        readDtdf(br, a);
        readInvf(br, a);
        if (!readEnvelope(br, a, 0) || !readNoise(br, a, 0)) return false;
        harmonics(a);
    } else {
        if (br.get1()) br.get(8);
        coupling_ = br.get1();
        if (coupling_) {
            if (!readGrid(br, a)) return false;
            copyGrid(b, a);
            readDtdf(br, a);
            readDtdf(br, b);
            readInvf(br, a);
            memcpy(b.invf[1], b.invf[0], sizeof(b.invf[0]));
            memcpy(b.invf[0], a.invf[0], sizeof(b.invf[0]));
            if (!readEnvelope(br, a, 0) || !readNoise(br, a, 0)) return false;
            if (!readEnvelope(br, b, 1) || !readNoise(br, b, 1)) return false;
        } else {
            if (!readGrid(br, a) || !readGrid(br, b)) return false;
            readDtdf(br, a);
            readDtdf(br, b);
            readInvf(br, a);
            readInvf(br, b);
            if (!readEnvelope(br, a, 0) || !readEnvelope(br, b, 1)) return false;
            if (!readNoise(br, a, 0) || !readNoise(br, b, 1)) return false;
        }
        harmonics(a);
        harmonics(b);
    }
    if (br.get1()) {                                   // bs_extended_data
        int left = (int)br.get(4);
        if (left == 15) left += (int)br.get(8);
        left *= 8;
        while (left > 7) {
            int id = (int)br.get(2);
            left -= 2;
            if (id == 2) psSeen_ = true;
            if (id == 2 && psEnabled_) {               // EXTENSION_ID_PS
                size_t q = br.pos();
                bool ok = ps_->parse(br, left);
                int used = (int)(br.pos() - q);
                if (ok) psFrame_ = true;
                if (used > left) { br.setPos(q + left); left = 0; }
                else left -= used;
            } else {
                br.skip(left);
                left = 0;
            }
        }
        if (left > 0) br.skip(left);
    }
    return (int)(br.pos() - p0) <= bitsAvail;
}

void AacSbr::parse(BitBuf& br, int bits, bool crc) {
    const size_t p0 = br.pos();
    reset_ = false;
    psFrame_ = false;
    if (crc) br.get(10);
    kx_[0] = kx_[1];
    m_[0] = m_[1];
    kxmPushed_ = true;
    if (br.get1()) readHeader(br);
    if (reset_ && !makeTables()) turnOff();
    if (start_) {
        int left = bits - (int)(br.pos() - p0);
        if (!readData(br, left)) turnOff();
    }
    if ((int)(br.pos() - p0) > bits) turnOff();
}

// ---------------------------------------------------------------- processamento

void AacSbr::dequant() {
    Ch& a = *ch_[0];
    Ch& b = *ch_[1];
    if (cpe_ && coupling_) {
        const int pan = a.ampRes ? 12 : 24;
        for (int e = 1; e <= a.numEnv; e++)
            for (int k = 0; k < n_[a.freqRes[e]]; k++) {
                float t1, t2;
                if (a.ampRes) {
                    t1 = ldexpf(1.0f, a.envQ[e][k] + 7);
                    t2 = ldexpf(1.0f, pan - b.envQ[e][k]);
                } else {
                    t1 = ldexpf(1.0f, (a.envQ[e][k] >> 1) + 7) * ((a.envQ[e][k] & 1) ? (float)M_SQRT2 : 1.0f);
                    int d = pan - b.envQ[e][k];
                    t2 = ldexpf(1.0f, d >> 1) * ((d & 1) ? (float)M_SQRT2 : 1.0f);
                }
                if (t1 > 1e20f) t1 = 1;
                float fac = t1 / (1.0f + t2);
                a.env[e][k] = fac;
                b.env[e][k] = fac * t2;
            }
        for (int e = 1; e <= a.numNoise; e++)
            for (int k = 0; k < nQ_; k++) {
                float t1 = ldexpf(1.0f, 6 - a.noiseQ[e][k] + 1);
                float t2 = ldexpf(1.0f, 12 - b.noiseQ[e][k]);
                float fac = t1 / (1.0f + t2);
                a.noise[e][k] = fac;
                b.noise[e][k] = fac * t2;
            }
        return;
    }
    for (int ch = 0; ch < (cpe_ ? 2 : 1); ch++) {
        Ch& c = *ch_[ch];
        for (int e = 1; e <= c.numEnv; e++)
            for (int k = 0; k < n_[c.freqRes[e]]; k++) {
                float v;
                if (c.ampRes) v = ldexpf(1.0f, c.envQ[e][k] + 6);
                else v = ldexpf(1.0f, (c.envQ[e][k] >> 1) + 6) * ((c.envQ[e][k] & 1) ? (float)M_SQRT2 : 1.0f);
                c.env[e][k] = v > 1e20f ? 1.0f : v;
            }
        for (int e = 1; e <= c.numNoise; e++)
            for (int k = 0; k < nQ_; k++) c.noise[e][k] = ldexpf(1.0f, 6 - c.noiseQ[e][k]);
    }
}

// Banco de análise de 32 bandas: 1024 amostras → 32 intervalos × 32 bandas complexas.
void AacSbr::analysis(const float* in, Ch& c) {
    const Tables& t = tables();
    float (*W)[32][2] = c.W[c.ypos];
    float u[64];
    for (int s = 0; s < 32; s++) {
        memmove(c.ana + 32, c.ana, sizeof(float) * 288);
        for (int j = 0; j < 32; j++) c.ana[31 - j] = in[s * 32 + j] * 32768.0f;
        for (int n = 0; n < 64; n++) {
            float acc = 0;
            for (int j = 0; j < 5; j++) acc += c.ana[n + 64 * j] * t.window[2 * (n + 64 * j)];
            u[n] = acc;
        }
        for (int k = 0; k < 32; k++) {
            float re = 0, im = 0;
            const float* cs = t.anaCos[k];
            const float* sn = t.anaSin[k];
            for (int n = 0; n < 64; n++) { re += u[n] * cs[n]; im += u[n] * sn[n]; }
            W[s][k][0] = re;
            W[s][k][1] = im;
        }
    }
}

void AacSbr::lfGen(Ch& c) {
    memset(xLow_, 0, sizeof(xLow_));
    const float (*cur)[32][2] = c.W[c.ypos];
    const float (*prev)[32][2] = c.W[c.ypos ^ 1];
    for (int k = 0; k < kx_[1]; k++)
        for (int i = kHfGen; i < 32 + kHfGen; i++) {
            xLow_[k][i][0] = cur[i - kHfGen][k][0];
            xLow_[k][i][1] = cur[i - kHfGen][k][1];
        }
    for (int k = 0; k < kx_[0]; k++)
        for (int i = 0; i < kHfGen; i++) {
            xLow_[k][i][0] = prev[i + 32 - kHfGen][k][0];
            xLow_[k][i][1] = prev[i + 32 - kHfGen][k][1];
        }
}

// Predição linear de 2ª ordem por banda baixa (covariância, norma 4.6.18.6.2).
void AacSbr::inverseFilter() {
    for (int k = 0; k < k_[0] && k < 32; k++) {
        const float (*x)[2] = xLow_[k];
        float r0 = 0, r1 = 0, i1 = 0, r2 = x[0][0] * x[2][0] + x[0][1] * x[2][1],
              i2 = x[0][0] * x[2][1] - x[0][1] * x[2][0];
        for (int i = 1; i < 38; i++) {
            r0 += x[i][0] * x[i][0] + x[i][1] * x[i][1];
            r1 += x[i][0] * x[i + 1][0] + x[i][1] * x[i + 1][1];
            i1 += x[i][0] * x[i + 1][1] - x[i][1] * x[i + 1][0];
            r2 += x[i][0] * x[i + 2][0] + x[i][1] * x[i + 2][1];
            i2 += x[i][0] * x[i + 2][1] - x[i][1] * x[i + 2][0];
        }
        // phi(i,j) da norma: p01 = phi(0,1), p02 = phi(0,2), p11 = phi(1,1), p12 = phi(1,2), p22 = phi(2,2)
        const float p02r = r2, p02i = i2;
        const float p12r = r1 + x[0][0] * x[1][0] + x[0][1] * x[1][1];
        const float p12i = i1 + x[0][0] * x[1][1] - x[0][1] * x[1][0];
        const float p22 = r0 + x[0][0] * x[0][0] + x[0][1] * x[0][1];
        const float p11 = r0 + x[38][0] * x[38][0] + x[38][1] * x[38][1];
        const float p01r = r1 + x[38][0] * x[39][0] + x[38][1] * x[39][1];
        const float p01i = i1 + x[38][0] * x[39][1] - x[38][1] * x[39][0];
        float* a0 = alpha0_[k];
        float* a1 = alpha1_[k];
        float dk = p22 * p11 - (p12r * p12r + p12i * p12i) / 1.000001f;
        if (dk == 0) {
            a1[0] = a1[1] = 0;
        } else {
            a1[0] = (p01r * p12r - p01i * p12i - p02r * p11) / dk;
            a1[1] = (p01r * p12i + p01i * p12r - p02i * p11) / dk;
        }
        if (p11 == 0) {
            a0[0] = a0[1] = 0;
        } else {
            a0[0] = -(p01r + a1[0] * p12r + a1[1] * p12i) / p11;
            a0[1] = -(p01i + a1[1] * p12r - a1[0] * p12i) / p11;
        }
        if (a1[0] * a1[0] + a1[1] * a1[1] >= 16.0f || a0[0] * a0[0] + a0[1] * a0[1] >= 16.0f)
            a0[0] = a0[1] = a1[0] = a1[1] = 0;
    }
}

void AacSbr::chirp(Ch& c) {
    static const float tab[4] = {0.0f, 0.75f, 0.9f, 0.98f};
    for (int i = 0; i < nQ_; i++) {
        float bw = c.invf[0][i] + c.invf[1][i] == 1 ? 0.6f : tab[c.invf[0][i]];
        if (bw < c.bw[i]) bw = 0.75f * bw + 0.25f * c.bw[i];
        else bw = 0.90625f * bw + 0.09375f * c.bw[i];
        c.bw[i] = bw < 0.015625f ? 0.0f : bw;
    }
}

bool AacSbr::hfGen(Ch& c) {
    int g = 0, k = kx_[1];
    const int start = 2 * c.tEnv[0] + kAdj, end = 2 * c.tEnv[c.numEnv] + kAdj;
    for (int j = 0; j < numPatches_; j++)
        for (int x = 0; x < patchNum_[j]; x++, k++) {
            if (k >= 64) return false;
            const int p = patchStart_[j] + x;
            if (p < 0 || p >= 32) return false;
            while (g <= nQ_ && k >= fNoise_[g]) g++;
            g--;
            if (g < 0) return false;
            const float bw = c.bw[g];
            const float a1r = alpha1_[p][0] * bw * bw, a1i = alpha1_[p][1] * bw * bw;
            const float a0r = alpha0_[p][0] * bw, a0i = alpha0_[p][1] * bw;
            const float (*lo)[2] = xLow_[p];
            float (*hi)[2] = xHigh_[k];
            for (int i = start; i < end; i++) {
                hi[i][0] = lo[i - 2][0] * a1r - lo[i - 2][1] * a1i + lo[i - 1][0] * a0r - lo[i - 1][1] * a0i + lo[i][0];
                hi[i][1] = lo[i - 2][1] * a1r + lo[i - 2][0] * a1i + lo[i - 1][1] * a0r + lo[i - 1][0] * a0i + lo[i][1];
            }
        }
    for (; k < kx_[1] + m_[1]; k++) memset(xHigh_[k], 0, sizeof(xHigh_[k]));
    return true;
}

bool AacSbr::mapping(Ch& c) {
    const int kx = kx_[1];
    memset(c.sIdx[1], 0, sizeof(c.sIdx) - sizeof(c.sIdx[0]));
    for (int e = 0; e < c.numEnv; e++) {
        const int res = c.freqRes[e + 1];
        const int ilim = n_[res];
        const int* table = res ? fHigh_ : fLow_;
        if (table[0] != kx) return false;
        for (int i = 0; i < ilim; i++)
            for (int m = table[i]; m < table[i + 1]; m++) eOrig_[e][m - kx] = c.env[e + 1][i];
        const int kq = (c.numNoise > 1) && (c.tEnv[e] >= c.tQ[1]);
        for (int i = 0; i < nQ_; i++)
            for (int m = fNoise_[i]; m < fNoise_[i + 1]; m++) qMapped_[e][m - kx] = c.noise[kq + 1][i];
        if (c.addHarmFlag)
            for (int i = 0; i < n_[1]; i++) {
                const int mid = ((fHigh_[i] + fHigh_[i + 1]) >> 1) - kx;
                c.sIdx[e + 1][mid] = c.addHarm[i] * (e >= c.eA[1] || c.sIdx[0][mid] == 1);
            }
        for (int i = 0; i < ilim; i++) {
            uint8_t any = 0;
            for (int m = table[i]; m < table[i + 1]; m++)
                if (c.sIdx[e + 1][m - kx]) { any = 1; break; }
            memset(&sMapped_[e][table[i] - kx], any, table[i + 1] - table[i]);
        }
    }
    memcpy(c.sIdx[0], c.sIdx[c.numEnv], sizeof(c.sIdx[0]));
    return true;
}

void AacSbr::envEstimate(Ch& c) {
    const int kx = kx_[1];
    for (int e = 0; e < c.numEnv; e++) {
        const int ilb = c.tEnv[e] * 2 + kAdj, iub = c.tEnv[e + 1] * 2 + kAdj;
        if (ilb >= 40) return;
        if (interpolFreq_) {
            const float recip = 0.5f / (c.tEnv[e + 1] - c.tEnv[e]);
            for (int m = 0; m < m_[1]; m++) {
                float sum = 0;
                for (int i = ilb; i < iub; i++)
                    sum += xHigh_[m + kx][i][0] * xHigh_[m + kx][i][0] + xHigh_[m + kx][i][1] * xHigh_[m + kx][i][1];
                eCurr_[e][m] = sum * recip;
            }
        } else {
            const int envSize = 2 * (c.tEnv[e + 1] - c.tEnv[e]);
            const int* table = c.freqRes[e + 1] ? fHigh_ : fLow_;
            for (int p = 0; p < n_[c.freqRes[e + 1]]; p++) {
                float sum = 0;
                for (int k = table[p]; k < table[p + 1]; k++)
                    for (int i = ilb; i < iub; i++)
                        sum += xHigh_[k][i][0] * xHigh_[k][i][0] + xHigh_[k][i][1] * xHigh_[k][i][1];
                sum /= (float)(envSize * (table[p + 1] - table[p]));
                for (int k = table[p]; k < table[p + 1]; k++) eCurr_[e][k - kx] = sum;
            }
        }
    }
}

void AacSbr::gainCalc(Ch& c) {
    static const float limGain[4] = {0.70795f, 1.0f, 1.41254f, 10000000000.0f};
    const int kx = kx_[1];
    for (int e = 0; e < c.numEnv; e++) {
        const int delta = !(e == c.eA[1] || e == c.eA[0]);
        for (int k = 0; k < nLim_; k++) {
            const int m0 = fLim_[k] - kx, m1 = fLim_[k + 1] - kx;
            float s0 = 0, s1 = 0;
            for (int m = m0; m < m1; m++) {
                const float temp = eOrig_[e][m] / (1.0f + qMapped_[e][m]);
                qM_[e][m] = sqrtf(temp * qMapped_[e][m]);
                sM_[e][m] = sqrtf(temp * c.sIdx[e + 1][m]);
                if (!sMapped_[e][m])
                    gain_[e][m] = sqrtf(eOrig_[e][m] / ((1.0f + eCurr_[e][m]) * (1.0f + qMapped_[e][m] * delta)));
                else
                    gain_[e][m] = sqrtf(eOrig_[e][m] * qMapped_[e][m] / ((1.0f + eCurr_[e][m]) * (1.0f + qMapped_[e][m])));
                gain_[e][m] += FLT_MIN;
            }
            for (int m = m0; m < m1; m++) { s0 += eOrig_[e][m]; s1 += eCurr_[e][m]; }
            float gMax = limGain[limiterGains_] * sqrtf((FLT_EPSILON + s0) / (FLT_EPSILON + s1));
            gMax = std::min(100000.0f, gMax);
            for (int m = m0; m < m1; m++) {
                float qMax = qM_[e][m] * gMax / gain_[e][m];
                qM_[e][m] = std::min(qM_[e][m], qMax);
                gain_[e][m] = std::min(gain_[e][m], gMax);
            }
            s0 = s1 = 0;
            for (int m = m0; m < m1; m++) {
                s0 += eOrig_[e][m];
                s1 += eCurr_[e][m] * gain_[e][m] * gain_[e][m] + sM_[e][m] * sM_[e][m] +
                      ((delta && !sM_[e][m]) ? qM_[e][m] * qM_[e][m] : 0.0f);
            }
            float boost = sqrtf((FLT_EPSILON + s0) / (FLT_EPSILON + s1));
            boost = std::min(1.584893192f, boost);
            for (int m = m0; m < m1; m++) {
                gain_[e][m] *= boost;
                qM_[e][m] *= boost;
                sM_[e][m] *= boost;
            }
        }
    }
}

void AacSbr::hfAssemble(Ch& c) {
    static const float hSmooth[5] = {0.33333333333333f, 0.30150283239582f, 0.21816949906249f,
                                     0.11516383427084f, 0.03183050093751f};
    const int hSL = smoothingMode_ ? 0 : 4;
    const int kx = kx_[1], mMax = m_[1];
    float (*Y)[64][2] = c.Y[c.ypos];
    int indexNoise = c.indexNoise, indexSine = c.indexSine;
    if (reset_) {
        for (int i = 0; i < hSL; i++) {
            memcpy(c.gTemp[i + 2 * c.tEnv[0]], gain_[0], sizeof(float) * mMax);
            memcpy(c.qTemp[i + 2 * c.tEnv[0]], qM_[0], sizeof(float) * mMax);
        }
    } else if (hSL) {
        for (int i = 0; i < 4; i++) {
            memcpy(c.gTemp[i + 2 * c.tEnv[0]], c.gTemp[i + 2 * c.tEnvOld], sizeof(c.gTemp[0]));
            memcpy(c.qTemp[i + 2 * c.tEnv[0]], c.qTemp[i + 2 * c.tEnvOld], sizeof(c.qTemp[0]));
        }
    }
    for (int e = 0; e < c.numEnv; e++)
        for (int i = 2 * c.tEnv[e]; i < 2 * c.tEnv[e + 1]; i++) {
            memcpy(c.gTemp[hSL + i], gain_[e], sizeof(float) * mMax);
            memcpy(c.qTemp[hSL + i], qM_[e], sizeof(float) * mMax);
        }
    const float phiSign = (kx & 1) ? -1.0f : 1.0f;
    for (int e = 0; e < c.numEnv; e++) {
        const bool transient = e == c.eA[0] || e == c.eA[1];
        for (int i = 2 * c.tEnv[e]; i < 2 * c.tEnv[e + 1]; i++) {
            float gBuf[48], qBuf[48];
            const float *gF, *qF;
            if (hSL && !transient) {
                for (int m = 0; m < mMax; m++) {
                    float g = 0, q = 0;
                    for (int j = 0; j <= hSL; j++) {
                        g += c.gTemp[i + hSL - j][m] * hSmooth[j];
                        q += c.qTemp[i + hSL - j][m] * hSmooth[j];
                    }
                    gBuf[m] = g;
                    qBuf[m] = q;
                }
                gF = gBuf;
                qF = qBuf;
            } else {
                gF = c.gTemp[i + hSL];
                qF = c.qTemp[i];
            }
            const float* sm = sM_[e];
            // fase da senoide: 0 → +re, 1 → ±im alternado, 2 → −re, 3 → ∓im alternado
            float s0 = indexSine == 0 ? 1.0f : indexSine == 2 ? -1.0f : 0.0f;
            float s1 = indexSine == 1 ? phiSign : indexSine == 3 ? -phiSign : 0.0f;
            int noise = indexNoise;
            for (int m = 0; m < mMax; m++) {
                float y0 = xHigh_[m + kx][i + kAdj][0] * gF[m];
                float y1 = xHigh_[m + kx][i + kAdj][1] * gF[m];
                noise = (noise + 1) & 0x1ff;
                if (sm[m]) {
                    y0 += sm[m] * s0;
                    y1 += sm[m] * s1;
                } else if (!transient) {
                    y0 += qF[m] * kSbrNoise[noise][0];
                    y1 += qF[m] * kSbrNoise[noise][1];
                }
                Y[i][m + kx][0] = y0;
                Y[i][m + kx][1] = y1;
                s1 = -s1;
            }
            indexNoise = (indexNoise + mMax) & 0x1ff;
            indexSine = (indexSine + 1) & 3;
        }
    }
    c.indexNoise = indexNoise;
    c.indexSine = indexSine;
}

void AacSbr::xGen(Ch& c, int ch) {
    float (*X)[64][2] = X_[ch];
    const float (*Y0)[64][2] = c.Y[c.ypos ^ 1];
    const float (*Y1)[64][2] = c.Y[c.ypos];
    const int iTemp = std::max(2 * c.tEnvOld - 32, 0);
    memset(X, 0, sizeof(X_[0]));
    for (int i = 0; i < iTemp; i++) {
        for (int k = 0; k < kx_[0]; k++) {
            X[i][k][0] = xLow_[k][i + kAdj][0];
            X[i][k][1] = xLow_[k][i + kAdj][1];
        }
        for (int k = kx_[0]; k < kx_[0] + m_[0]; k++) {
            X[i][k][0] = Y0[i + 32][k][0];
            X[i][k][1] = Y0[i + 32][k][1];
        }
    }
    for (int i = iTemp; i < 38; i++) {
        for (int k = 0; k < kx_[1]; k++) {
            X[i][k][0] = xLow_[k][i + kAdj][0];
            X[i][k][1] = xLow_[k][i + kAdj][1];
        }
        if (i < 32)
            for (int k = kx_[1]; k < kx_[1] + m_[1]; k++) {
                X[i][k][0] = Y1[i][k][0];
                X[i][k][1] = Y1[i][k][1];
            }
    }
}

// Banco de síntese de 64 bandas: 32 intervalos → 2048 amostras.
void AacSbr::synthesis(int ch, float* out, int stride) {
    const Tables& t = tables();
    float* v = ch_[ch]->synth;
    const float (*X)[64][2] = X_[ch];
    for (int s = 0; s < 32; s++) {
        memmove(v + 128, v, sizeof(float) * (1280 - 128));
        const float* xs = &X[s][0][0];
        float re[64], im[64];
        for (int k = 0; k < 64; k++) { re[k] = xs[2 * k]; im[k] = xs[2 * k + 1]; }
        for (int n = 0; n < 128; n++) {
            const float* cs = t.synCos[n];
            const float* sn = t.synSin[n];
            float acc = 0;
            for (int k = 0; k < 64; k++) acc += re[k] * cs[k] - im[k] * sn[k];
            v[n] = acc;
        }
        float* o = out + (size_t)s * 64 * stride;
        for (int j = 0; j < 64; j++) {
            float acc = 0;
            for (int i = 0; i < 5; i++) {
                acc += v[256 * i + j] * t.window[128 * i + j];
                acc += v[256 * i + 192 + j] * t.window[128 * i + 64 + j];
            }
            o[(size_t)j * stride] = acc * (1.0f / 32768.0f);
        }
    }
}

void AacSbr::apply(const float* const* in, float* const* out, int outCh, int stride) {
    const int nch = cpe_ ? 2 : 1;
    if (start_ && !ready_) turnOff();
    if (!kxmPushed_) {
        kx_[0] = kx_[1];
        m_[0] = m_[1];
    } else {
        kxmPushed_ = false;
    }
    if (start_) {
        dequant();
        ready_ = false;
    }
    for (int ch = 0; ch < nch; ch++) {
        Ch& c = *ch_[ch];
        analysis(in[ch], c);
        lfGen(c);
        c.ypos ^= 1;
        if (start_) {
            inverseFilter();
            chirp(c);
            if (hfGen(c) && mapping(c)) {
                envEstimate(c);
                gainCalc(c);
                hfAssemble(c);
            }
        }
        xGen(c, ch);
    }
    if (!cpe_ && outCh == 2) {
        if (ps_ && psFrame_) ps_->apply(X_[0], X_[1], kx_[1] + m_[1]);
        else if (ps_) ps_->applyDefault(X_[0], X_[1], kx_[1] + m_[1]);
        else memcpy(X_[1], X_[0], sizeof(X_[0]));
        psFrame_ = false;
        synthesis(0, out[0], stride);
        synthesis(1, out[1], stride);
        return;
    }
    for (int ch = 0; ch < nch && ch < outCh; ch++) synthesis(ch, out[ch], stride);
}

} // namespace pm
