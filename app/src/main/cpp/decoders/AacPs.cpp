#include "AacPs.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace pm {

namespace {
struct HuffCode { uint32_t code; int len; int sym; };
struct HuffBook { const HuffCode* codes; int n; };
#include "sbr_tables.inc"

constexpr int kBias = 64;
enum { IID_DF1, IID_DT1, IID_DF0, IID_DT0, ICC_DF, ICC_DT, IPD_DF, IPD_DT, OPD_DF, OPD_DT };

constexpr int kNrParBands[2] = {20, 34};
constexpr int kNrIpdopdBands[2] = {11, 17};
constexpr int kNrBands[2] = {71, 91};
constexpr int kDecayCutoff[2] = {10, 32};
constexpr int kNrAllpassBands[2] = {30, 50};
constexpr int kShortDelayBand[2] = {42, 62};

struct Tables {
    Huffman book[10];
    float pdRe[512], pdIm[512];
    float HA[46][8][4], HB[46][8][4];
    float f20[8][8][2], f34_0[12][8][2], f34_1[8][8][2], f34_2[4][8][2];
    float qFract[2][50][3][2];
    float phiFract[2][50][2];

    static void protoFilters(float (*f)[8][2], const float* proto, int bands) {
        for (int q = 0; q < bands; q++)
            for (int n = 0; n < 7; n++) {
                double theta = 2 * M_PI * (q + 0.5) * (n - 6) / bands;
                f[q][n][0] = (float)(proto[n] * std::cos(theta));
                f[q][n][1] = (float)(proto[n] * -std::sin(theta));
            }
    }

    Tables() {
        for (int b = 0; b < 10; b++) {
            std::vector<Huffman::Code> codes;
            for (int i = 0; i < kPsHuffBooks[b].n; i++) {
                const HuffCode& c = kPsHuffBooks[b].codes[i];
                codes.push_back({c.code, c.len, c.sym + kBias});
            }
            book[b].build(codes, 9);
        }
        static const float ipdSin[8] = {0, (float)M_SQRT1_2, 1, (float)M_SQRT1_2, 0, -(float)M_SQRT1_2, -1, -(float)M_SQRT1_2};
        static const float ipdCos[8] = {1, (float)M_SQRT1_2, 0, -(float)M_SQRT1_2, -1, -(float)M_SQRT1_2, 0, (float)M_SQRT1_2};
        for (int a = 0; a < 8; a++)
            for (int b = 0; b < 8; b++)
                for (int c = 0; c < 8; c++) {
                    float re = 0.25f * ipdCos[a] + 0.5f * ipdCos[b] + ipdCos[c];
                    float im = 0.25f * ipdSin[a] + 0.5f * ipdSin[b] + ipdSin[c];
                    float mag = (float)(1 / std::hypot(im, re));
                    pdRe[a * 64 + b * 8 + c] = re * mag;
                    pdIm[a * 64 + b * 8 + c] = im * mag;
                }
        static const float iidDequant[46] = {
            0.05623413251903f, 0.12589254117942f, 0.19952623149689f, 0.31622776601684f,
            0.44668359215096f, 0.63095734448019f, 0.79432823472428f, 1,
            1.25892541179417f, 1.58489319246111f, 2.23872113856834f, 3.16227766016838f,
            5.01187233627272f, 7.94328234724282f, 17.7827941003892f,
            0.00316227766017f, 0.00562341325190f, 0.01f, 0.01778279410039f,
            0.03162277660168f, 0.05623413251903f, 0.07943282347243f, 0.11220184543020f,
            0.15848931924611f, 0.22387211385683f, 0.31622776601684f, 0.39810717055350f,
            0.50118723362727f, 0.63095734448019f, 0.79432823472428f, 1,
            1.25892541179417f, 1.58489319246111f, 1.99526231496888f, 2.51188643150958f,
            3.16227766016838f, 4.46683592150963f, 6.30957344480193f, 8.91250938133745f,
            12.5892541179417f, 17.7827941003892f, 31.6227766016838f, 56.2341325190349f,
            100, 177.827941003892f, 316.227766016837f};
        static const float iccInvq[8] = {1, 0.937f, 0.84118f, 0.60092f, 0.36764f, 0, -0.589f, -1};
        static const float acosIccInvq[8] = {0, 0.35685527f, 0.57133466f, 0.92614472f, 1.1943263f,
                                             (float)(M_PI / 2), 2.2006171f, (float)M_PI};
        for (int iid = 0; iid < 46; iid++) {
            const float c = iidDequant[iid];
            const float c1 = (float)M_SQRT2 / sqrtf(1.0f + c * c);
            const float c2 = c * c1;
            for (int icc = 0; icc < 8; icc++) {
                // mistura A (icc_mode < 3)
                float alpha = 0.5f * acosIccInvq[icc];
                float beta = alpha * (c1 - c2) * (float)M_SQRT1_2;
                HA[iid][icc][0] = c2 * cosf(beta + alpha);
                HA[iid][icc][1] = c1 * cosf(beta - alpha);
                HA[iid][icc][2] = c2 * sinf(beta + alpha);
                HA[iid][icc][3] = c1 * sinf(beta - alpha);
                // mistura B
                float rho = std::max(iccInvq[icc], 0.05f);
                float al = 0.5f * atan2f(2.0f * c * rho, c * c - 1.0f);
                float mu = c + 1.0f / c;
                mu = sqrtf(1 + (4 * rho * rho - 4) / (mu * mu));
                float gamma = atanf(sqrtf((1.0f - mu) / (1.0f + mu)));
                if (al < 0) al += (float)(M_PI / 2);
                HB[iid][icc][0] = (float)M_SQRT2 * cosf(al) * cosf(gamma);
                HB[iid][icc][1] = (float)M_SQRT2 * sinf(al) * cosf(gamma);
                HB[iid][icc][2] = -(float)M_SQRT2 * sinf(al) * sinf(gamma);
                HB[iid][icc][3] = (float)M_SQRT2 * cosf(al) * sinf(gamma);
            }
        }
        static const int8_t fc20[10] = {-3, -1, 1, 3, 5, 7, 10, 14, 18, 22};
        static const int8_t fc34[32] = {2, 6, 10, 14, 18, 22, 26, 30, 34, -10, -6, -2, 51, 57, 15, 21,
                                        27, 33, 39, 45, 54, 66, 78, 42, 102, 66, 78, 90, 102, 114, 126, 90};
        static const float links[3] = {0.43f, 0.75f, 0.347f};
        const float gainDelay = 0.39f;
        for (int t = 0; t < 2; t++) {
            const int bands = t ? 50 : 30;
            for (int k = 0; k < bands; k++) {
                double fc;
                if (!t) fc = k < 10 ? fc20[k] * 0.125 : k - 6.5f;
                else fc = k < 32 ? fc34[k] / 24.0 : k - 26.5f;
                for (int m = 0; m < 3; m++) {
                    double th = -M_PI * links[m] * fc;
                    qFract[t][k][m][0] = (float)std::cos(th);
                    qFract[t][k][m][1] = (float)std::sin(th);
                }
                double th = -M_PI * gainDelay * fc;
                phiFract[t][k][0] = (float)std::cos(th);
                phiFract[t][k][1] = (float)std::sin(th);
            }
        }
        static const float g0Q8[7] = {0.00746082949812f, 0.02270420949825f, 0.04546865930473f, 0.07266113929591f,
                                      0.09885108575264f, 0.11793710567217f, 0.125f};
        static const float g0Q12[7] = {0.04081179924692f, 0.03812810994926f, 0.05144908135699f, 0.06399831151592f,
                                       0.07428313801106f, 0.08100347892914f, 0.08333333333333f};
        static const float g1Q8[7] = {0.01565675600122f, 0.03752716391991f, 0.05417891378782f, 0.08417044116767f,
                                      0.10307344158036f, 0.12222452249753f, 0.125f};
        static const float g2Q4[7] = {-0.05908211155639f, -0.04871498374946f, 0.0f, 0.07778723915851f,
                                      0.16486303567403f, 0.23279856662996f, 0.25f};
        protoFilters(f20, g0Q8, 8);
        protoFilters(f34_0, g0Q12, 12);
        protoFilters(f34_1, g1Q8, 8);
        protoFilters(f34_2, g2Q4, 4);
    }
};

const Tables& tables() {
    static const Tables t;
    return t;
}

// Filtro complexo de 13 coeficientes (simétrico) sobre in[0..12]; n bandas, saída com passo stride.
void hybridFilter(float (*out)[2], const float (*in)[2], const float (*f)[8][2], int stride, int n) {
    float re0[6], re1[6], im0[6], im1[6];
    for (int j = 0; j < 6; j++) {
        re0[j] = in[j][0] + in[12 - j][0];
        re1[j] = in[j][1] - in[12 - j][1];
        im0[j] = in[j][1] + in[12 - j][1];
        im1[j] = in[j][0] - in[12 - j][0];
    }
    for (int i = 0; i < n; i++) {
        float sr = f[i][6][0] * in[6][0];
        float si = f[i][6][0] * in[6][1];
        for (int j = 0; j < 6; j++) {
            sr += f[i][j][0] * re0[j] - f[i][j][1] * re1[j];
            si += f[i][j][0] * im0[j] + f[i][j][1] * im1[j];
        }
        out[i * stride][0] = sr;
        out[i * stride][1] = si;
    }
}

void mapIdx10to20(int8_t* o, const int8_t* p, bool full) {
    int b;
    if (full) b = 9;
    else { b = 4; o[10] = 0; }
    for (; b >= 0; b--) o[2 * b + 1] = o[2 * b] = p[b];
}

void mapIdx34to20(int8_t* o, const int8_t* p, bool full) {
    o[0] = (int8_t)((2 * p[0] + p[1]) / 3);
    o[1] = (int8_t)((p[1] + 2 * p[2]) / 3);
    o[2] = (int8_t)((2 * p[3] + p[4]) / 3);
    o[3] = (int8_t)((p[4] + 2 * p[5]) / 3);
    o[4] = (int8_t)((p[6] + p[7]) / 2);
    o[5] = (int8_t)((p[8] + p[9]) / 2);
    o[6] = p[10];
    o[7] = p[11];
    o[8] = (int8_t)((p[12] + p[13]) / 2);
    o[9] = (int8_t)((p[14] + p[15]) / 2);
    o[10] = p[16];
    if (full) {
        o[11] = p[17];
        o[12] = p[18];
        o[13] = p[19];
        o[14] = (int8_t)((p[20] + p[21]) / 2);
        o[15] = (int8_t)((p[22] + p[23]) / 2);
        o[16] = (int8_t)((p[24] + p[25]) / 2);
        o[17] = (int8_t)((p[26] + p[27]) / 2);
        o[18] = (int8_t)((p[28] + p[29] + p[30] + p[31]) / 4);
        o[19] = (int8_t)((p[32] + p[33]) / 2);
    }
}

void mapVal34to20(float* p) {
    p[0] = (2 * p[0] + p[1]) * 0.33333333f;
    p[1] = (p[1] + 2 * p[2]) * 0.33333333f;
    p[2] = (2 * p[3] + p[4]) * 0.33333333f;
    p[3] = (p[4] + 2 * p[5]) * 0.33333333f;
    p[4] = (p[6] + p[7]) * 0.5f;
    p[5] = (p[8] + p[9]) * 0.5f;
    p[6] = p[10];
    p[7] = p[11];
    p[8] = (p[12] + p[13]) * 0.5f;
    p[9] = (p[14] + p[15]) * 0.5f;
    p[10] = p[16];
    p[11] = p[17];
    p[12] = p[18];
    p[13] = p[19];
    p[14] = (p[20] + p[21]) * 0.5f;
    p[15] = (p[22] + p[23]) * 0.5f;
    p[16] = (p[24] + p[25]) * 0.5f;
    p[17] = (p[26] + p[27]) * 0.5f;
    p[18] = (p[28] + p[29] + p[30] + p[31]) * 0.25f;
    p[19] = (p[32] + p[33]) * 0.5f;
}

// Índice da banda de 34 (ou 20) → banda de origem dos mapeamentos 10/20 → 34.
const int8_t kMap10to34[34] = {0, 0, 0, 1, 1, 1, 2, 2, 2, 2, 3, 3, 4, 4, 4, 4, 5, 5, 6, 6,
                               7, 7, 7, 7, 8, 8, 8, 8, 9, 9, 9, 9, 9, 9};

void mapIdx10to34(int8_t* o, const int8_t* p, bool full) {
    const int n = full ? 34 : 17;
    for (int i = 0; i < n; i++) o[i] = p[kMap10to34[i]];
    if (!full) o[16] = 0;
}

void mapIdx20to34(int8_t* o, const int8_t* p, bool full) {
    if (full) {
        o[33] = p[19]; o[32] = p[19];
        o[31] = p[18]; o[30] = p[18]; o[29] = p[18]; o[28] = p[18];
        o[27] = p[17]; o[26] = p[17];
        o[25] = p[16]; o[24] = p[16];
        o[23] = p[15]; o[22] = p[15];
        o[21] = p[14]; o[20] = p[14];
        o[19] = p[13]; o[18] = p[12]; o[17] = p[11];
    }
    o[16] = p[10];
    o[15] = p[9]; o[14] = p[9];
    o[13] = p[8]; o[12] = p[8];
    o[11] = p[7]; o[10] = p[6];
    o[9] = p[5]; o[8] = p[5];
    o[7] = p[4]; o[6] = p[4];
    o[5] = p[3];
    o[4] = (int8_t)((p[2] + p[3]) / 2);
    o[3] = p[2];
    o[2] = p[1];
    o[1] = (int8_t)((p[0] + p[1]) / 2);
    o[0] = p[0];
}

void mapVal20to34(float* p) {
    p[33] = p[19]; p[32] = p[19];
    p[31] = p[18]; p[30] = p[18]; p[29] = p[18]; p[28] = p[18];
    p[27] = p[17]; p[26] = p[17];
    p[25] = p[16]; p[24] = p[16];
    p[23] = p[15]; p[22] = p[15];
    p[21] = p[14]; p[20] = p[14];
    p[19] = p[13]; p[18] = p[12]; p[17] = p[11]; p[16] = p[10];
    p[15] = p[9]; p[14] = p[9];
    p[13] = p[8]; p[12] = p[8];
    p[11] = p[7]; p[10] = p[6];
    p[9] = p[5]; p[8] = p[5];
    p[7] = p[4]; p[6] = p[4];
    p[5] = p[3];
    p[4] = (p[2] + p[3]) * 0.5f;
    p[3] = p[2];
    p[2] = p[1];
    p[1] = (p[0] + p[1]) * 0.5f;
}

// Remapeia os parâmetros para a resolução em uso; devolve o vetor a usar.
const int8_t (*remap(int8_t (*buf)[34], const int8_t (*par)[34], int numPar, int numEnv, bool full, bool to34))[34] {
    if (to34) {
        if (numPar == 20 || numPar == 11) {
            for (int e = 0; e < numEnv; e++) mapIdx20to34(buf[e], par[e], full);
            return buf;
        }
        if (numPar == 10 || numPar == 5) {
            for (int e = 0; e < numEnv; e++) mapIdx10to34(buf[e], par[e], full);
            return buf;
        }
        return par;
    }
    if (numPar == 34 || numPar == 17) {
        for (int e = 0; e < numEnv; e++) mapIdx34to20(buf[e], par[e], full);
        return buf;
    }
    if (numPar == 10 || numPar == 5) {
        for (int e = 0; e < numEnv; e++) mapIdx10to20(buf[e], par[e], full);
        return buf;
    }
    return par;
}
}  // namespace

AacPs::AacPs() { tables(); }

void AacPs::flush() {
    memset(inBuf_, 0, sizeof(inBuf_));
    memset(delay_, 0, sizeof(delay_));
    memset(apDelay_, 0, sizeof(apDelay_));
    memset(peakDecayNrg_, 0, sizeof(peakDecayNrg_));
    memset(powerSmooth_, 0, sizeof(powerSmooth_));
    memset(peakDecayDiffSmooth_, 0, sizeof(peakDecayDiffSmooth_));
}

// ---------------------------------------------------------------- leitura

bool AacPs::parse(BitBuf& host, int bits) {
    static const int numEnvTab[2][4] = {{0, 1, 2, 4}, {1, 2, 3, 4}};
    static const int nrIidIcc[6] = {10, 20, 34, 10, 20, 34};
    static const int nrIpd[6] = {5, 11, 17, 5, 11, 17};
    BitBuf br = host;
    const size_t p0 = br.pos();
    const Tables& t = tables();

    // dt: delta no tempo (em relação ao envelope anterior); senão, em frequência.
    auto readPar = [&](int8_t (*par)[34], int num, int book, int e, bool dt, int mask, int lim, bool absLim) -> bool {
        if (dt) {
            int ep = std::max(e ? e - 1 : numEnvOld_ - 1, 0);
            for (int b = 0; b < num; b++) {
                int d = t.book[book].decode(br);
                if (d < 0) return false;
                int v = par[ep][b] + d - kBias;
                if (mask) v &= mask;
                par[e][b] = (int8_t)v;
                if (absLim ? std::abs(v) > lim : (unsigned)v > (unsigned)lim) return false;
            }
        } else {
            int v = 0;
            for (int b = 0; b < num; b++) {
                int d = t.book[book].decode(br);
                if (d < 0) return false;
                v += d - kBias;
                if (mask) v &= mask;
                par[e][b] = (int8_t)v;
                if (absLim ? std::abs(v) > lim : (unsigned)v > (unsigned)lim) return false;
            }
        }
        return true;
    };

    auto fail = [&]() {
        start_ = false;
        host.setPos(p0 + bits);
        memset(iid_, 0, sizeof(iid_));
        memset(icc_, 0, sizeof(icc_));
        memset(ipd_, 0, sizeof(ipd_));
        memset(opd_, 0, sizeof(opd_));
        return false;
    };

    const int header = br.get1();
    if (header) {
        enableIid_ = br.get1();
        if (enableIid_) {
            int mode = (int)br.get(3);
            if (mode > 5) return fail();
            nrIid_ = nrIidIcc[mode];
            iidQuant_ = mode > 2;
            nrIpdopd_ = nrIpd[mode];
        }
        enableIcc_ = br.get1();
        if (enableIcc_) {
            iccMode_ = (int)br.get(3);
            if (iccMode_ > 5) return fail();
            nrIcc_ = nrIidIcc[iccMode_];
        }
        enableExt_ = br.get1();
    }
    frameClass_ = br.get1();
    numEnvOld_ = numEnv_;
    numEnv_ = numEnvTab[frameClass_][br.get(2)];
    border_[0] = -1;
    if (frameClass_) {
        for (int e = 1; e <= numEnv_; e++) {
            border_[e] = (int)br.get(5);
            if (border_[e] < border_[e - 1]) return fail();
        }
    } else {
        const int sh = numEnv_ == 4 ? 2 : numEnv_ == 2 ? 1 : 0;
        for (int e = 1; e <= numEnv_; e++) border_[e] = (e * kSlots >> sh) - 1;
    }
    const int iidLim = 7 + 8 * iidQuant_;
    if (enableIid_) {
        static const int iidBook[4] = {IID_DF0, IID_DF1, IID_DT0, IID_DT1};
        for (int e = 0; e < numEnv_; e++) {
            int dt = br.get1();
            if (!readPar(iid_, nrIid_, iidBook[2 * dt + iidQuant_], e, dt, 0, iidLim, true)) return fail();
        }
    } else {
        memset(iid_, 0, sizeof(iid_));
    }
    if (enableIcc_) {
        for (int e = 0; e < numEnv_; e++) {
            int dt = br.get1();
            if (!readPar(icc_, nrIcc_, dt ? ICC_DT : ICC_DF, e, dt, 0, 7, false)) return fail();
        }
    } else {
        memset(icc_, 0, sizeof(icc_));
    }
    if (enableExt_) {
        int cnt = (int)br.get(4);
        if (cnt == 15) cnt += (int)br.get(8);
        cnt *= 8;
        while (cnt > 7) {
            int id = (int)br.get(2);
            int used = 0;
            if (id == 0) {
                size_t q = br.pos();
                enableIpdopd_ = br.get1();
                if (enableIpdopd_)
                    for (int e = 0; e < numEnv_; e++) {
                        int dt = br.get1();
                        readPar(ipd_, nrIpdopd_, dt ? IPD_DT : IPD_DF, e, dt, 7, 7, false);
                        dt = br.get1();
                        readPar(opd_, nrIpdopd_, dt ? OPD_DT : OPD_DF, e, dt, 7, 7, false);
                    }
                br.get1();
                used = (int)(br.pos() - q);
            }
            cnt -= 2 + used;
        }
        if (cnt < 0) return fail();
        br.skip(cnt);
    }
    // completa os envelopes até o fim do quadro
    if (!numEnv_ || border_[numEnv_] < kSlots - 1) {
        int src = numEnv_ ? numEnv_ - 1 : numEnvOld_ - 1;
        if (src >= 0 && src != numEnv_) {
            if (enableIid_) memcpy(iid_[numEnv_], iid_[src], sizeof(iid_[0]));
            if (enableIcc_) memcpy(icc_[numEnv_], icc_[src], sizeof(icc_[0]));
            if (enableIpdopd_) {
                memcpy(ipd_[numEnv_], ipd_[src], sizeof(ipd_[0]));
                memcpy(opd_[numEnv_], opd_[src], sizeof(opd_[0]));
            }
        }
        if (enableIid_)
            for (int b = 0; b < nrIid_; b++)
                if (std::abs(iid_[numEnv_][b]) > iidLim) return fail();
        if (enableIcc_)
            for (int b = 0; b < nrIid_; b++)
                if ((unsigned)icc_[numEnv_][b] > 7u) return fail();
        numEnv_++;
        border_[numEnv_] = kSlots - 1;
    }
    is34Old_ = is34_;
    if (enableIid_ || enableIcc_)
        is34_ = (enableIid_ && nrIid_ == 34) || (enableIcc_ && nrIcc_ == 34);
    if (!enableIpdopd_) {
        memset(ipd_, 0, sizeof(ipd_));
        memset(opd_, 0, sizeof(opd_));
    }
    if (header) start_ = true;
    const int used = (int)(br.pos() - p0);
    if (used > bits) return fail();
    host.setPos(br.pos());
    return start_;
}

// ---------------------------------------------------------------- processamento

void AacPs::hybridAnalysis(float L[38][64][2], bool is34) {
    const Tables& t = tables();
    for (int i = 0; i < 5; i++)
        for (int j = 0; j < 38; j++) {
            inBuf_[i][j + 6][0] = L[j][i][0];
            inBuf_[i][j + 6][1] = L[j][i][1];
        }
    if (is34) {
        for (int n = 0; n < 32; n++) {
            hybridFilter(&Lbuf_[0][n], inBuf_[0] + n, t.f34_0, 32, 12);
            hybridFilter(&Lbuf_[12][n], inBuf_[1] + n, t.f34_1, 32, 8);
            hybridFilter(&Lbuf_[20][n], inBuf_[2] + n, t.f34_2, 32, 4);
            hybridFilter(&Lbuf_[24][n], inBuf_[3] + n, t.f34_2, 32, 4);
            hybridFilter(&Lbuf_[28][n], inBuf_[4] + n, t.f34_2, 32, 4);
        }
        for (int k = 5; k < 64; k++)
            for (int j = 0; j < 32; j++) {
                Lbuf_[27 + k][j][0] = L[j][k][0];
                Lbuf_[27 + k][j][1] = L[j][k][1];
            }
    } else {
        static const float g1Q2[7] = {0.0f, 0.01899487526049f, 0.0f, -0.07293139167538f, 0.0f, 0.30596630545168f, 0.5f};
        for (int n = 0; n < 32; n++) {
            float tmp[8][2];
            hybridFilter(tmp, inBuf_[0] + n, t.f20, 1, 8);
            Lbuf_[0][n][0] = tmp[6][0]; Lbuf_[0][n][1] = tmp[6][1];
            Lbuf_[1][n][0] = tmp[7][0]; Lbuf_[1][n][1] = tmp[7][1];
            Lbuf_[2][n][0] = tmp[0][0]; Lbuf_[2][n][1] = tmp[0][1];
            Lbuf_[3][n][0] = tmp[1][0]; Lbuf_[3][n][1] = tmp[1][1];
            Lbuf_[4][n][0] = tmp[2][0] + tmp[5][0]; Lbuf_[4][n][1] = tmp[2][1] + tmp[5][1];
            Lbuf_[5][n][0] = tmp[3][0] + tmp[4][0]; Lbuf_[5][n][1] = tmp[3][1] + tmp[4][1];
        }
        // bandas QMF 1 e 2: filtro real de 2 bandas (a 1 com saídas trocadas)
        for (int q = 1; q <= 2; q++) {
            const int base = q == 1 ? 6 : 8;
            const int rev = q == 1;
            for (int n = 0; n < 32; n++) {
                const float (*in)[2] = inBuf_[q] + n;
                float reIn = g1Q2[6] * in[6][0], imIn = g1Q2[6] * in[6][1];
                float reOp = 0, imOp = 0;
                for (int j = 0; j < 6; j += 2) {
                    reOp += g1Q2[j + 1] * (in[j + 1][0] + in[12 - j - 1][0]);
                    imOp += g1Q2[j + 1] * (in[j + 1][1] + in[12 - j - 1][1]);
                }
                Lbuf_[base + rev][n][0] = reIn + reOp;
                Lbuf_[base + rev][n][1] = imIn + imOp;
                Lbuf_[base + !rev][n][0] = reIn - reOp;
                Lbuf_[base + !rev][n][1] = imIn - imOp;
            }
        }
        for (int k = 3; k < 64; k++)
            for (int j = 0; j < 32; j++) {
                Lbuf_[7 + k][j][0] = L[j][k][0];
                Lbuf_[7 + k][j][1] = L[j][k][1];
            }
    }
    for (int i = 0; i < 5; i++) memcpy(inBuf_[i], inBuf_[i] + 32, 6 * sizeof(inBuf_[i][0]));
}

void AacPs::hybridSynthesis(float out[38][64][2], float in[kMaxSsb][32][2], bool is34) {
    for (int n = 0; n < 32; n++) {
        if (is34) {
            float s[5][2] = {};
            for (int i = 0; i < 12; i++) { s[0][0] += in[i][n][0]; s[0][1] += in[i][n][1]; }
            for (int i = 0; i < 8; i++) { s[1][0] += in[12 + i][n][0]; s[1][1] += in[12 + i][n][1]; }
            for (int i = 0; i < 4; i++) {
                s[2][0] += in[20 + i][n][0]; s[2][1] += in[20 + i][n][1];
                s[3][0] += in[24 + i][n][0]; s[3][1] += in[24 + i][n][1];
                s[4][0] += in[28 + i][n][0]; s[4][1] += in[28 + i][n][1];
            }
            for (int k = 0; k < 5; k++) { out[n][k][0] = s[k][0]; out[n][k][1] = s[k][1]; }
            for (int k = 5; k < 64; k++) { out[n][k][0] = in[27 + k][n][0]; out[n][k][1] = in[27 + k][n][1]; }
        } else {
            out[n][0][0] = in[0][n][0] + in[1][n][0] + in[2][n][0] + in[3][n][0] + in[4][n][0] + in[5][n][0];
            out[n][0][1] = in[0][n][1] + in[1][n][1] + in[2][n][1] + in[3][n][1] + in[4][n][1] + in[5][n][1];
            out[n][1][0] = in[6][n][0] + in[7][n][0];
            out[n][1][1] = in[6][n][1] + in[7][n][1];
            out[n][2][0] = in[8][n][0] + in[9][n][0];
            out[n][2][1] = in[8][n][1] + in[9][n][1];
            for (int k = 3; k < 64; k++) { out[n][k][0] = in[7 + k][n][0]; out[n][k][1] = in[7 + k][n][1]; }
        }
    }
}

void AacPs::decorrelation(bool is34) {
    const Tables& t = tables();
    const int8_t* kToI = is34 ? kPsKToI34 : kPsKToI20;
    float power[34][32];
    float gainT[34][32];
    const float peakDecay = 0.76592833836465f, aSmooth = 0.25f, impact = 1.5f;
    memset(power, 0, sizeof(power));
    if ((int)is34 != is34Old_) {
        memset(peakDecayNrg_, 0, sizeof(peakDecayNrg_));
        memset(powerSmooth_, 0, sizeof(powerSmooth_));
        memset(peakDecayDiffSmooth_, 0, sizeof(peakDecayDiffSmooth_));
        memset(delay_, 0, sizeof(delay_));
        memset(apDelay_, 0, sizeof(apDelay_));
    }
    for (int k = 0; k < kNrBands[is34]; k++) {
        float* p = power[kToI[k]];
        for (int n = 0; n < 32; n++) p[n] += Lbuf_[k][n][0] * Lbuf_[k][n][0] + Lbuf_[k][n][1] * Lbuf_[k][n][1];
    }
    // detecção de transientes
    for (int i = 0; i < kNrParBands[is34]; i++)
        for (int n = 0; n < 32; n++) {
            peakDecayNrg_[i] = std::max(peakDecay * peakDecayNrg_[i], power[i][n]);
            powerSmooth_[i] += aSmooth * (power[i][n] - powerSmooth_[i]);
            peakDecayDiffSmooth_[i] += aSmooth * (peakDecayNrg_[i] - power[i][n] - peakDecayDiffSmooth_[i]);
            float denom = impact * peakDecayDiffSmooth_[i];
            gainT[i][n] = denom > powerSmooth_[i] ? powerSmooth_[i] / denom : 1.0f;
        }
    // passa-tudas fracionárias nas bandas baixas; atraso simples nas demais
    static const float a[3] = {0.65143905753106f, 0.56471812200776f, 0.48954165955695f};
    int k = 0;
    for (; k < kNrAllpassBands[is34]; k++) {
        const int b = kToI[k];
        float slope = 1.f - 0.05f * (k - kDecayCutoff[is34]);
        slope = std::min(1.0f, std::max(0.0f, slope));
        memcpy(delay_[k], delay_[k] + 32, kMaxDelay * sizeof(delay_[k][0]));
        memcpy(delay_[k] + kMaxDelay, Lbuf_[k], 32 * sizeof(delay_[k][0]));
        for (int m = 0; m < kLinks; m++) memcpy(apDelay_[k][m], apDelay_[k][m] + 32, 5 * sizeof(apDelay_[k][m][0]));
        const float* phi = t.phiFract[is34][k];
        const float (*q)[2] = t.qFract[is34][k];
        float ag[3];
        for (int m = 0; m < 3; m++) ag[m] = a[m] * slope;
        const float (*dl)[2] = delay_[k] + kMaxDelay - 2;
        for (int n = 0; n < 32; n++) {
            float inRe = dl[n][0] * phi[0] - dl[n][1] * phi[1];
            float inIm = dl[n][0] * phi[1] + dl[n][1] * phi[0];
            for (int m = 0; m < kLinks; m++) {
                float aRe = ag[m] * inRe, aIm = ag[m] * inIm;
                float ldRe = apDelay_[k][m][n + 2 - m][0], ldIm = apDelay_[k][m][n + 2 - m][1];
                float apdRe = inRe, apdIm = inIm;
                inRe = ldRe * q[m][0] - ldIm * q[m][1] - aRe;
                inIm = ldRe * q[m][1] + ldIm * q[m][0] - aIm;
                apDelay_[k][m][n + 5][0] = apdRe + ag[m] * inRe;
                apDelay_[k][m][n + 5][1] = apdIm + ag[m] * inIm;
            }
            Rbuf_[k][n][0] = gainT[b][n] * inRe;
            Rbuf_[k][n][1] = gainT[b][n] * inIm;
        }
    }
    for (; k < kNrBands[is34]; k++) {
        const int b = kToI[k];
        const int d = k < kShortDelayBand[is34] ? 14 : 1;
        memcpy(delay_[k], delay_[k] + 32, kMaxDelay * sizeof(delay_[k][0]));
        memcpy(delay_[k] + kMaxDelay, Lbuf_[k], 32 * sizeof(delay_[k][0]));
        const float (*src)[2] = delay_[k] + kMaxDelay - d;
        for (int n = 0; n < 32; n++) {
            Rbuf_[k][n][0] = src[n][0] * gainT[b][n];
            Rbuf_[k][n][1] = src[n][1] * gainT[b][n];
        }
    }
}

void AacPs::stereoProcessing(bool is34) {
    const Tables& t = tables();
    const int8_t* kToI = is34 ? kPsKToI34 : kPsKToI20;
    const float (*lut)[8][4] = iccMode_ < 3 ? t.HA : t.HB;
    int8_t iidBuf[kMaxEnv][34], iccBuf[kMaxEnv][34], ipdBuf[kMaxEnv][34], opdBuf[kMaxEnv][34];
    if (numEnvOld_) {
        for (int p = 0; p < 2; p++) {
            memcpy(H11_[p][0], H11_[p][numEnvOld_], sizeof(H11_[p][0]));
            memcpy(H12_[p][0], H12_[p][numEnvOld_], sizeof(H12_[p][0]));
            memcpy(H21_[p][0], H21_[p][numEnvOld_], sizeof(H21_[p][0]));
            memcpy(H22_[p][0], H22_[p][numEnvOld_], sizeof(H22_[p][0]));
        }
    }
    const int8_t (*iidM)[34] = remap(iidBuf, iid_, nrIid_, numEnv_, true, is34);
    const int8_t (*iccM)[34] = remap(iccBuf, icc_, nrIcc_, numEnv_, true, is34);
    const int8_t (*ipdM)[34] = ipd_;
    const int8_t (*opdM)[34] = opd_;
    if (enableIpdopd_) {
        ipdM = remap(ipdBuf, ipd_, nrIpdopd_, numEnv_, false, is34);
        opdM = remap(opdBuf, opd_, nrIpdopd_, numEnv_, false, is34);
    }
    if (is34 != (bool)is34Old_) {
        for (int p = 0; p < 2; p++) {
            float* hs[4] = {H11_[p][0], H12_[p][0], H21_[p][0], H22_[p][0]};
            for (float* h : hs) is34 ? mapVal20to34(h) : mapVal34to20(h);
        }
        memset(ipdHist_, 0, sizeof(ipdHist_));
        memset(opdHist_, 0, sizeof(opdHist_));
    }
    for (int e = 0; e < numEnv_; e++) {
        for (int b = 0; b < kNrParBands[is34]; b++) {
            const float* h = lut[iidM[e][b] + 7 + 23 * iidQuant_][iccM[e][b]];
            float h11 = h[0], h12 = h[1], h21 = h[2], h22 = h[3];
            if (enableIpdopd_ && b < kNrIpdopdBands[is34]) {
                int opdIdx = opdHist_[b] * 8 + opdM[e][b];
                int ipdIdx = ipdHist_[b] * 8 + ipdM[e][b];
                float opdRe = t.pdRe[opdIdx], opdIm = t.pdIm[opdIdx];
                float ipdRe = t.pdRe[ipdIdx], ipdIm = t.pdIm[ipdIdx];
                opdHist_[b] = (int8_t)(opdIdx & 0x3f);
                ipdHist_[b] = (int8_t)(ipdIdx & 0x3f);
                float adjRe = opdRe * ipdRe + opdIm * ipdIm;
                float adjIm = opdIm * ipdRe - opdRe * ipdIm;
                H11_[1][e + 1][b] = h11 * opdIm;
                H12_[1][e + 1][b] = h12 * adjIm;
                H21_[1][e + 1][b] = h21 * opdIm;
                H22_[1][e + 1][b] = h22 * adjIm;
                h11 *= opdRe;
                h12 *= adjRe;
                h21 *= opdRe;
                h22 *= adjRe;
            }
            H11_[0][e + 1][b] = h11;
            H12_[0][e + 1][b] = h12;
            H21_[0][e + 1][b] = h21;
            H22_[0][e + 1][b] = h22;
        }
        const int start = border_[e], stop = border_[e + 1];
        if (stop <= start) continue;
        const float width = 1.0f / (stop - start);
        for (int k = 0; k < kNrBands[is34]; k++) {
            const int b = kToI[k];
            float h0 = H11_[0][e][b], h1 = H12_[0][e][b], h2 = H21_[0][e][b], h3 = H22_[0][e][b];
            const float s0 = (H11_[0][e + 1][b] - h0) * width, s1 = (H12_[0][e + 1][b] - h1) * width;
            const float s2 = (H21_[0][e + 1][b] - h2) * width, s3 = (H22_[0][e + 1][b] - h3) * width;
            float (*l)[2] = Lbuf_[k] + 1 + start;
            float (*r)[2] = Rbuf_[k] + 1 + start;
            if (enableIpdopd_) {
                const float sg = ((is34 && k <= 13 && k >= 9) || (!is34 && k <= 1)) ? -1.0f : 1.0f;
                float g0 = sg * H11_[1][e][b], g1 = sg * H12_[1][e][b], g2 = sg * H21_[1][e][b], g3 = sg * H22_[1][e][b];
                const float t0 = (H11_[1][e + 1][b] - g0) * width, t1 = (H12_[1][e + 1][b] - g1) * width;
                const float t2 = (H21_[1][e + 1][b] - g2) * width, t3 = (H22_[1][e + 1][b] - g3) * width;
                for (int n = 0; n < stop - start; n++) {
                    const float lr = l[n][0], li = l[n][1], rr = r[n][0], ri = r[n][1];
                    h0 += s0; h1 += s1; h2 += s2; h3 += s3;
                    g0 += t0; g1 += t1; g2 += t2; g3 += t3;
                    l[n][0] = h0 * lr + h2 * rr - g0 * li - g2 * ri;
                    l[n][1] = h0 * li + h2 * ri + g0 * lr + g2 * rr;
                    r[n][0] = h1 * lr + h3 * rr - g1 * li - g3 * ri;
                    r[n][1] = h1 * li + h3 * ri + g1 * lr + g3 * rr;
                }
            } else {
                for (int n = 0; n < stop - start; n++) {
                    const float lr = l[n][0], li = l[n][1], rr = r[n][0], ri = r[n][1];
                    h0 += s0; h1 += s1; h2 += s2; h3 += s3;
                    l[n][0] = h0 * lr + h2 * rr;
                    l[n][1] = h0 * li + h2 * ri;
                    r[n][0] = h1 * lr + h3 * rr;
                    r[n][1] = h1 * li + h3 * ri;
                }
            }
        }
    }
}

void AacPs::apply(float L[38][64][2], float R[38][64][2], int top) {
    if (!start_) {
        memcpy(R, L, sizeof(float) * 38 * 64 * 2);
        return;
    }
    const bool is34 = is34_;
    top += kNrBands[is34] - 64;
    if (top < 0) top = 0;
    if (top < kNrBands[is34]) memset(delay_ + top, 0, (kNrBands[is34] - top) * sizeof(delay_[0]));
    if (top < kNrAllpassBands[is34]) memset(apDelay_ + top, 0, (kNrAllpassBands[is34] - top) * sizeof(apDelay_[0]));
    hybridAnalysis(L, is34);
    decorrelation(is34);
    stereoProcessing(is34);
    hybridSynthesis(L, Lbuf_, is34);
    hybridSynthesis(R, Rbuf_, is34);
}

} // namespace pm
