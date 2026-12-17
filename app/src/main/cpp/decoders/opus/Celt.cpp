// Decodificador CELT em float. Segue a especificação normativa do Opus (RFC 6716 e
// a implementação de referência, que é a definição normativa do formato); código
// reescrito para o PlayerMusica.
#include "Celt.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace pm {

#include "celt_tables.inc"

namespace {

constexpr int BITRES = 3;
constexpr int ALLOC_STEPS = 6;
constexpr int FINE_OFFSET = 21;
constexpr int MAX_FINE_BITS = 8;
constexpr int QTHETA_OFFSET = 4;
constexpr int QTHETA_OFFSET_TWOPHASE = 16;
constexpr int SPREAD_NONE = 0, SPREAD_NORMAL = 2, SPREAD_AGGRESSIVE = 3;
constexpr int COMBFILTER_MINPERIOD = 15;
constexpr float PREEMPH = 0.85000610f;

const uint8_t kTrimIcdf[11] = {126, 124, 119, 109, 87, 41, 19, 9, 4, 2, 0};
const uint8_t kSpreadIcdf[4] = {25, 23, 2, 0};
const uint8_t kTapsetIcdf[3] = {2, 1, 0};
const uint8_t kSmallEnergyIcdf[3] = {2, 1, 0};
const uint8_t kLog2FracTable[24] = {0, 8, 13, 16, 19, 21, 23, 24, 26, 27, 28, 29, 30, 31, 32, 32, 33, 34, 34, 35, 36, 36, 37, 37};
const float kPredCoef[4] = {29440 / 32768.f, 26112 / 32768.f, 21248 / 32768.f, 16384 / 32768.f};
const float kBetaCoef[4] = {30147 / 32768.f, 22282 / 32768.f, 12124 / 32768.f, 6554 / 32768.f};
const float kBetaIntra = 4915 / 32768.f;
const signed char kTfSelect[4][8] = {
    {0, -1, 0, -1, 0, -1, 0, -1}, {0, -1, 0, -2, 1, 0, 1, -1}, {0, -2, 0, -3, 2, 0, 1, -1}, {0, -2, 0, -3, 3, 0, 1, -1}};
const int kOrderyTable[] = {1, 0, 3, 0, 2, 1, 7, 0, 4, 3, 6, 1, 5, 2, 15, 0, 8, 7, 12, 3, 11, 4, 14, 1, 9, 6, 13, 2, 10, 5};
const float kCombGains[3][3] = {{0.3066406250f, 0.2170410156f, 0.1296386719f}, {0.4638671875f, 0.2680664062f, 0.f}, {0.7998046875f, 0.1000976562f, 0.f}};

inline int imin(int a, int b) { return a < b ? a : b; }
inline int imax(int a, int b) { return a > b ? a : b; }
inline int ilog(uint32_t x) { return RangeDecoder::ilog(x); }
inline uint32_t lcg(uint32_t s) { return 1664525u * s + 1013904223u; }
inline int fracMul16(int a, int b) { return (16384 + (int32_t)(int16_t)a * (int16_t)b) >> 15; }
inline int32_t sdiv(int32_t n, int32_t d) { return n < 0 ? -(int32_t)((uint32_t)(-n) / (uint32_t)d) : (int32_t)((uint32_t)n / (uint32_t)d); }

int bitexactCos(int x) {
    int32_t tmp = (4096 + (int32_t)x * x) >> 13;
    int x2 = tmp;
    x2 = (32767 - x2) + fracMul16(x2, (-7651 + fracMul16(x2, (8277 + fracMul16(-626, x2)))));
    return 1 + x2;
}
int bitexactLog2tan(int isin, int icos) {
    int lc = ilog(icos), ls = ilog(isin);
    icos <<= 15 - lc;
    isin <<= 15 - ls;
    return (ls - lc) * (1 << 11) + fracMul16(isin, fracMul16(isin, -2597) + 7932) - fracMul16(icos, fracMul16(icos, -2597) + 7932);
}
unsigned isqrt32(uint32_t v) {
    unsigned g = 0;
    int bshift = (ilog(v) - 1) >> 1;
    unsigned b = 1u << bshift;
    do {
        uint32_t t = (((uint32_t)g << 1) + b) << bshift;
        if (t <= v) { g += b; v -= t; }
        b >>= 1; bshift--;
    } while (bshift >= 0);
    return g;
}

inline int getPulses(int i) { return i < 8 ? i : (8 + (i & 7)) << ((i >> 3) - 1); }
inline const uint8_t* cacheFor(int LM, int band) { return kCacheBits50 + kCacheIndex50[(LM + 1) * 21 + band]; }
int bits2pulses(int band, int LM, int bits) {
    const uint8_t* cache = cacheFor(LM, band);
    int lo = 0, hi = cache[0];
    bits--;
    for (int i = 0; i < 6; i++) {
        int mid = (lo + hi + 1) >> 1;
        if ((int)cache[mid] >= bits) hi = mid; else lo = mid;
    }
    if (bits - (lo == 0 ? -1 : (int)cache[lo]) <= (int)cache[hi] - bits) return lo;
    return hi;
}
inline int pulses2bits(int band, int LM, int pulses) {
    const uint8_t* cache = cacheFor(LM, band);
    return pulses == 0 ? 0 : cache[pulses] + 1;
}

// U(N,K) do codificador de pulsos (CWRS): só usamos linhas min(N,K) <= 14.
struct PvqTable {
    uint32_t u[16][260];
    PvqTable() {
        uint64_t t[16][260] = {};
        t[0][0] = 1;                                         // U(0,0) = 1, U(0,K>0) = 0
        for (int n = 1; n < 16; n++) {
            t[n][0] = 0;
            for (int k = 1; k < 260; k++) {
                uint64_t a = t[n - 1][k] + t[n][k - 1] + t[n - 1][k - 1];
                t[n][k] = a > 0xffffffffull ? 0xffffffffull : a;
            }
        }
        for (int n = 0; n < 16; n++) for (int k = 0; k < 260; k++) u[n][k] = (uint32_t)t[n][k];
    }
    // U(n,k) com simetria
    uint32_t U(int n, int k) const { return n <= k ? (n < 16 ? u[n][k] : 0xffffffffu) : (k < 16 ? u[k][n] : 0xffffffffu); }
};
const PvqTable& pvq() { static PvqTable t; return t; }

float cwrsi(int n, int k, uint32_t i, int* y) {
    const PvqTable& T = pvq();
    float yy = 0;
    while (n > 2) {
        uint32_t p, q;
        int s, k0, val;
        if (k >= n) {
            p = T.U(n, k + 1);
            s = -(i >= p);
            i -= p & s;
            k0 = k;
            q = T.U(n, n);
            if (q > i) {
                k = n;
                do p = T.U(--k, n); while (p > i);
            } else {
                for (p = T.U(n, k); p > i; p = T.U(n, k)) k--;
            }
            i -= p;
            val = (k0 - k + s) ^ s;
            *y++ = val;
            yy += (float)val * val;
        } else {
            p = T.U(k, n);
            q = T.U(k + 1, n);
            if (p <= i && i < q) {
                i -= p;
                *y++ = 0;
            } else {
                s = -(i >= q);
                i -= q & s;
                k0 = k;
                do p = T.U(--k, n); while (p > i);
                i -= p;
                val = (k0 - k + s) ^ s;
                *y++ = val;
                yy += (float)val * val;
            }
        }
        n--;
    }
    uint32_t p = 2 * k + 1;
    int s = -(i >= p);
    i -= p & s;
    int k0 = k;
    k = (i + 1) >> 1;
    if (k) i -= 2 * k - 1;
    int val = (k0 - k + s) ^ s;
    *y++ = val;
    yy += (float)val * val;
    s = -(int)i;
    val = (k + s) ^ s;
    *y = val;
    yy += (float)val * val;
    return yy;
}

void expRotation1(float* X, int len, int stride, float c, float s) {
    float ms = -s;
    float* x = X;
    for (int i = 0; i < len - stride; i++) {
        float x1 = x[0], x2 = x[stride];
        x[stride] = c * x2 + s * x1;
        *x++ = c * x1 + ms * x2;
    }
    x = &X[len - 2 * stride - 1];
    for (int i = len - 2 * stride - 1; i >= 0; i--) {
        float x1 = x[0], x2 = x[stride];
        x[stride] = c * x2 + s * x1;
        *x-- = c * x1 + ms * x2;
    }
}

void expRotation(float* X, int len, int dir, int stride, int K, int spread) {
    static const int factorTab[3] = {15, 10, 5};
    if (2 * K >= len || spread == SPREAD_NONE) return;
    int factor = factorTab[spread - 1];
    float gain = (float)len / (float)(len + factor * K);
    float theta = 0.5f * gain * gain;
    float c = (float)std::cos(0.5 * M_PI * theta);
    float s = (float)std::cos(0.5 * M_PI * (1.0f - theta));
    int stride2 = 0;
    if (len >= 8 * stride) {
        stride2 = 1;
        while ((stride2 * stride2 + stride2) * stride + (stride >> 2) < len) stride2++;
    }
    len = len / stride;
    for (int i = 0; i < stride; i++) {
        if (dir < 0) {
            if (stride2) expRotation1(X + i * len, len, stride2, s, c);
            expRotation1(X + i * len, len, 1, c, s);
        } else {
            expRotation1(X + i * len, len, 1, c, -s);
            if (stride2) expRotation1(X + i * len, len, stride2, s, -c);
        }
    }
}

void renormalise(float* X, int N, float gain) {
    float E = 1e-15f;
    for (int i = 0; i < N; i++) E += X[i] * X[i];
    float g = gain / std::sqrt(E);
    for (int i = 0; i < N; i++) X[i] *= g;
}

void haar1(float* X, int N0, int stride) {
    N0 >>= 1;
    for (int i = 0; i < stride; i++)
        for (int j = 0; j < N0; j++) {
            float a = 0.70710678f * X[stride * 2 * j + i];
            float b = 0.70710678f * X[stride * (2 * j + 1) + i];
            X[stride * 2 * j + i] = a + b;
            X[stride * (2 * j + 1) + i] = a - b;
        }
}

void deinterleaveHadamard(float* X, int N0, int stride, int hadamard) {
    float tmp[176 * 8];
    int N = N0 * stride;
    if (hadamard) {
        const int* ordery = kOrderyTable + stride - 2;
        for (int i = 0; i < stride; i++) for (int j = 0; j < N0; j++) tmp[ordery[i] * N0 + j] = X[j * stride + i];
    } else {
        for (int i = 0; i < stride; i++) for (int j = 0; j < N0; j++) tmp[i * N0 + j] = X[j * stride + i];
    }
    memcpy(X, tmp, sizeof(float) * N);
}

void interleaveHadamard(float* X, int N0, int stride, int hadamard) {
    float tmp[176 * 8];
    int N = N0 * stride;
    if (hadamard) {
        const int* ordery = kOrderyTable + stride - 2;
        for (int i = 0; i < stride; i++) for (int j = 0; j < N0; j++) tmp[j * stride + i] = X[ordery[i] * N0 + j];
    } else {
        for (int i = 0; i < stride; i++) for (int j = 0; j < N0; j++) tmp[j * stride + i] = X[i * N0 + j];
    }
    memcpy(X, tmp, sizeof(float) * N);
}

int computeQn(int N, int b, int offset, int pulseCap, int stereo) {
    static const int16_t exp2Table8[8] = {16384, 17866, 19483, 21247, 23170, 25267, 27554, 30048};
    int N2 = 2 * N - 1;
    if (stereo && N == 2) N2--;
    int qb = sdiv(b + N2 * offset, N2);
    qb = imin(b - pulseCap - (4 << BITRES), qb);
    qb = imin(8 << BITRES, qb);
    int qn;
    if (qb < (1 << BITRES >> 1)) qn = 1;
    else {
        qn = exp2Table8[qb & 0x7] >> (14 - (qb >> BITRES));
        qn = (qn + 1) >> 1 << 1;
    }
    return qn;
}

void stereoMerge(float* X, float* Y, float mid, int N) {
    float xp = 0, side = 0;
    for (int j = 0; j < N; j++) { xp += Y[j] * X[j]; side += Y[j] * Y[j]; }
    xp *= mid;
    float El = mid * mid + side - 2 * xp;
    float Er = mid * mid + side + 2 * xp;
    if (Er < 6e-4f || El < 6e-4f) { memcpy(Y, X, sizeof(float) * N); return; }
    float lgain = 1.f / std::sqrt(El), rgain = 1.f / std::sqrt(Er);
    for (int j = 0; j < N; j++) {
        float l = mid * X[j], r = Y[j];
        X[j] = lgain * (l - r);
        Y[j] = rgain * (l + r);
    }
}

void combFilter(float* y, float* x, int T0, int T1, int N, float g0, float g1, int tapset0, int tapset1,
                const float* window, int overlap) {
    if (g0 == 0 && g1 == 0) { if (x != y) memmove(y, x, sizeof(float) * N); return; }
    T0 = imax(T0, COMBFILTER_MINPERIOD);
    T1 = imax(T1, COMBFILTER_MINPERIOD);
    float g00 = g0 * kCombGains[tapset0][0], g01 = g0 * kCombGains[tapset0][1], g02 = g0 * kCombGains[tapset0][2];
    float g10 = g1 * kCombGains[tapset1][0], g11 = g1 * kCombGains[tapset1][1], g12 = g1 * kCombGains[tapset1][2];
    float x1 = x[-T1 + 1], x2 = x[-T1], x3 = x[-T1 - 1], x4 = x[-T1 - 2];
    if (g0 == g1 && T0 == T1 && tapset0 == tapset1) overlap = 0;
    int i;
    for (i = 0; i < overlap; i++) {
        float x0 = x[i - T1 + 2];
        float f = window[i] * window[i];
        y[i] = x[i] + ((1.f - f) * g00) * x[i - T0] + ((1.f - f) * g01) * (x[i - T0 + 1] + x[i - T0 - 1]) +
               ((1.f - f) * g02) * (x[i - T0 + 2] + x[i - T0 - 2]) + (f * g10) * x2 + (f * g11) * (x1 + x3) +
               (f * g12) * (x0 + x4);
        x4 = x3; x3 = x2; x2 = x1; x1 = x0;
    }
    if (g1 == 0) { if (x != y) memmove(y + overlap, x + overlap, sizeof(float) * (N - overlap)); return; }
    // parte com filtro constante
    float* yy = y + i;
    float* xx = x + i;
    int n = N - i;
    x4 = xx[-T1 - 2]; x3 = xx[-T1 - 1]; x2 = xx[-T1]; x1 = xx[-T1 + 1];
    for (int j = 0; j < n; j++) {
        float x0 = xx[j - T1 + 2];
        yy[j] = xx[j] + g10 * x2 + g11 * (x1 + x3) + g12 * (x0 + x4);
        x4 = x3; x3 = x2; x2 = x1; x1 = x0;
    }
}

} // namespace

struct CeltDecoder::BandCtx {
    int i, intensity, spread, tfChange;
    RangeDecoder* ec;
    int32_t remainingBits;
    uint32_t seed;
    int avoidSplitNoise;
};

CeltDecoder::CeltDecoder() {
    for (int lm = 0; lm < 4; lm++) imdct_[lm].init(2 * (kShort << lm), 1.0);
    memcpy(window_, kWindow120, sizeof(window_));
    reset();
}

void CeltDecoder::init(int channels) { CC_ = channels; reset(); }

void CeltDecoder::reset() {
    memset(mem_, 0, sizeof(mem_));
    memset(oldBandE_, 0, sizeof(oldBandE_));
    for (int i = 0; i < 2 * kNbBands; i++) { oldLogE_[i] = oldLogE2_[i] = -28.f; background_[i] = 0; }
    preemph_[0] = preemph_[1] = 0;
    pfPeriod_ = pfPeriodOld_ = pfTapset_ = pfTapsetOld_ = 0;
    pfGain_ = pfGainOld_ = 0;
    rng = 0;
}

// ---------------------------------------------------------------- alocação de bits
int CeltDecoder::computeAllocation(int start, int end, const int* offsets, const int* cap, int allocTrim, int* intensity,
                                   int* dualStereo, int32_t total, int32_t* balanceOut, int* bits, int* ebits,
                                   int* finePriority, int C, int LM, RangeDecoder& ec) {
    const int16_t* eBands = kEband5ms;
    const int len = kNbBands;
    total = imax(total, 0);
    int skipStart = start;
    int skipRsv = total >= 1 << BITRES ? 1 << BITRES : 0;
    total -= skipRsv;
    int intensityRsv = 0, dualStereoRsv = 0;
    if (C == 2) {
        intensityRsv = kLog2FracTable[end - start];
        if (intensityRsv > total) intensityRsv = 0;
        else {
            total -= intensityRsv;
            dualStereoRsv = total >= 1 << BITRES ? 1 << BITRES : 0;
            total -= dualStereoRsv;
        }
    }
    int bits1[kNbBands], bits2[kNbBands], thresh[kNbBands], trimOffset[kNbBands];
    for (int j = start; j < end; j++) {
        thresh[j] = imax(C << BITRES, (3 * (eBands[j + 1] - eBands[j]) << LM << BITRES) >> 4);
        trimOffset[j] = C * (eBands[j + 1] - eBands[j]) * (allocTrim - 5 - LM) * (end - j - 1) * (1 << (LM + BITRES)) >> 6;
        if ((eBands[j + 1] - eBands[j]) << LM == 1) trimOffset[j] -= C << BITRES;
    }
    int lo = 1, hi = 11 - 1;
    do {
        int done = 0, psum = 0, mid = (lo + hi) >> 1;
        for (int j = end; j-- > start;) {
            int N = eBands[j + 1] - eBands[j];
            int bitsj = C * N * kBandAllocation[mid * len + j] << LM >> 2;
            if (bitsj > 0) bitsj = imax(0, bitsj + trimOffset[j]);
            bitsj += offsets[j];
            if (bitsj >= thresh[j] || done) { done = 1; psum += imin(bitsj, cap[j]); }
            else if (bitsj >= C << BITRES) psum += C << BITRES;
        }
        if (psum > total) hi = mid - 1; else lo = mid + 1;
    } while (lo <= hi);
    hi = lo--;
    for (int j = start; j < end; j++) {
        int N = eBands[j + 1] - eBands[j];
        int b1 = C * N * kBandAllocation[lo * len + j] << LM >> 2;
        int b2 = hi >= 11 ? cap[j] : C * N * kBandAllocation[hi * len + j] << LM >> 2;
        if (b1 > 0) b1 = imax(0, b1 + trimOffset[j]);
        if (b2 > 0) b2 = imax(0, b2 + trimOffset[j]);
        if (lo > 0) b1 += offsets[j];
        b2 += offsets[j];
        if (offsets[j] > 0) skipStart = j;
        b2 = imax(0, b2 - b1);
        bits1[j] = b1; bits2[j] = b2;
    }

    // interp_bits2pulses
    const int allocFloor = C << BITRES;
    const int stereo = C > 1;
    const int logM = LM << BITRES;
    lo = 0; hi = 1 << ALLOC_STEPS;
    int32_t psum;
    for (int i = 0; i < ALLOC_STEPS; i++) {
        int mid = (lo + hi) >> 1;
        psum = 0;
        int done = 0;
        for (int j = end; j-- > start;) {
            int tmp = bits1[j] + (int)((int32_t)mid * bits2[j] >> ALLOC_STEPS);
            if (tmp >= thresh[j] || done) { done = 1; psum += imin(tmp, cap[j]); }
            else if (tmp >= allocFloor) psum += allocFloor;
        }
        if (psum > total) hi = mid; else lo = mid;
    }
    psum = 0;
    int done = 0;
    for (int j = end; j-- > start;) {
        int tmp = bits1[j] + (int)((int32_t)lo * bits2[j] >> ALLOC_STEPS);
        if (tmp < thresh[j] && !done) tmp = tmp >= allocFloor ? allocFloor : 0;
        else done = 1;
        tmp = imin(tmp, cap[j]);
        bits[j] = tmp;
        psum += tmp;
    }
    int codedBands;
    for (codedBands = end;; codedBands--) {
        int j = codedBands - 1;
        if (j <= skipStart) { total += skipRsv; break; }
        int32_t left = total - psum;
        int32_t percoeff = (int32_t)((uint32_t)left / (uint32_t)(eBands[codedBands] - eBands[start]));
        left -= (eBands[codedBands] - eBands[start]) * percoeff;
        int rem = imax(left - (eBands[j] - eBands[start]), 0);
        int bandWidth = eBands[codedBands] - eBands[j];
        int bandBits = (int)(bits[j] + percoeff * bandWidth + rem);
        if (bandBits >= imax(thresh[j], allocFloor + (1 << BITRES))) {
            if (ec.bitLogp(1)) break;
            psum += 1 << BITRES;
            bandBits -= 1 << BITRES;
        }
        psum -= bits[j] + intensityRsv;
        if (intensityRsv > 0) intensityRsv = kLog2FracTable[j - start];
        psum += intensityRsv;
        if (bandBits >= allocFloor) { psum += allocFloor; bits[j] = allocFloor; }
        else bits[j] = 0;
    }
    if (intensityRsv > 0) *intensity = start + (int)ec.decodeUint(codedBands + 1 - start);
    else *intensity = 0;
    if (*intensity <= start) { total += dualStereoRsv; dualStereoRsv = 0; }
    *dualStereo = dualStereoRsv > 0 ? ec.bitLogp(1) : 0;

    int32_t left = total - psum;
    int32_t percoeff = (int32_t)((uint32_t)left / (uint32_t)(eBands[codedBands] - eBands[start]));
    left -= (eBands[codedBands] - eBands[start]) * percoeff;
    for (int j = start; j < codedBands; j++) bits[j] += (int)percoeff * (eBands[j + 1] - eBands[j]);
    for (int j = start; j < codedBands; j++) {
        int tmp = (int)imin(left, eBands[j + 1] - eBands[j]);
        bits[j] += tmp;
        left -= tmp;
    }
    int32_t balance = 0;
    int j;
    for (j = start; j < codedBands; j++) {
        int N0 = eBands[j + 1] - eBands[j], N = N0 << LM;
        int32_t bit = (int32_t)bits[j] + balance, excess;
        if (N > 1) {
            excess = std::max<int32_t>(bit - cap[j], 0);
            bits[j] = bit - excess;
            int den = C * N + ((C == 2 && N > 2 && !*dualStereo && j < *intensity) ? 1 : 0);
            int NClogN = den * (kLogn400[j] + logM);
            int offset = (NClogN >> 1) - den * FINE_OFFSET;
            if (N == 2) offset += den << BITRES >> 2;
            if (bits[j] + offset < den * 2 << BITRES) offset += NClogN >> 2;
            else if (bits[j] + offset < den * 3 << BITRES) offset += NClogN >> 3;
            ebits[j] = imax(0, bits[j] + offset + (den << (BITRES - 1)));
            ebits[j] = (int)((uint32_t)ebits[j] / (uint32_t)den) >> BITRES;
            if (C * ebits[j] > (bits[j] >> BITRES)) ebits[j] = bits[j] >> stereo >> BITRES;
            ebits[j] = imin(ebits[j], MAX_FINE_BITS);
            finePriority[j] = ebits[j] * (den << BITRES) >= bits[j] + offset;
            bits[j] -= C * ebits[j] << BITRES;
        } else {
            excess = std::max<int32_t>(0, bit - (C << BITRES));
            bits[j] = bit - excess;
            ebits[j] = 0;
            finePriority[j] = 1;
        }
        if (excess > 0) {
            int extraFine = imin(excess >> (stereo + BITRES), MAX_FINE_BITS - ebits[j]);
            ebits[j] += extraFine;
            int extraBits = extraFine * C << BITRES;
            finePriority[j] = extraBits >= excess - balance;
            excess -= extraBits;
        }
        balance = excess;
    }
    *balanceOut = balance;
    for (; j < end; j++) {
        ebits[j] = bits[j] >> stereo >> BITRES;
        bits[j] = 0;
        finePriority[j] = ebits[j] < 1;
    }
    return codedBands;
}

// ---------------------------------------------------------------- bandas
unsigned CeltDecoder::algUnquant(float* X, int N, int K, int spread, int B, RangeDecoder& ec, float gain) {
    int iy[176];
    const PvqTable& T = pvq();
    uint32_t V = T.U(N, K) + T.U(N, K + 1);
    float Ryy = cwrsi(N, K, ec.decodeUint(V), iy);
    float g = gain / std::sqrt(Ryy);
    for (int i = 0; i < N; i++) X[i] = g * iy[i];
    expRotation(X, N, -1, B, K, spread);
    if (B <= 1) return 1;
    int N0 = N / B;
    unsigned mask = 0;
    for (int i = 0; i < B; i++) {
        int t = 0;
        for (int j = 0; j < N0; j++) t |= iy[i * N0 + j];
        mask |= (unsigned)(t != 0) << i;
    }
    return mask;
}

void CeltDecoder::computeTheta(BandCtx& ctx, SplitCtx& sc, float* X, float* Y, int N, int* b, int B, int B0, int LM,
                               int stereo, int* fill) {
    RangeDecoder& ec = *ctx.ec;
    const int i = ctx.i;
    int pulseCap = kLogn400[i] + LM * (1 << BITRES);
    int offset = (pulseCap >> 1) - (stereo && N == 2 ? QTHETA_OFFSET_TWOPHASE : QTHETA_OFFSET);
    int qn = computeQn(N, *b, offset, pulseCap, stereo);
    if (stereo && i >= ctx.intensity) qn = 1;
    int itheta = 0, inv = 0;
    int32_t tell = (int32_t)ec.tellFrac();
    if (qn != 1) {
        if (stereo && N > 2) {
            int p0 = 3, x0 = qn / 2;
            int ft = p0 * (x0 + 1) + x0;
            int fs = (int)ec.decode(ft);
            int x = fs < (x0 + 1) * p0 ? fs / p0 : x0 + 1 + (fs - (x0 + 1) * p0);
            ec.update(x <= x0 ? p0 * x : (x - 1 - x0) + (x0 + 1) * p0, x <= x0 ? p0 * (x + 1) : (x - x0) + (x0 + 1) * p0, ft);
            itheta = x;
        } else if (B0 > 1 || stereo) {
            itheta = (int)ec.decodeUint(qn + 1);
        } else {
            int fs, fl, ft = ((qn >> 1) + 1) * ((qn >> 1) + 1);
            int fm = (int)ec.decode(ft);
            if (fm < ((qn >> 1) * ((qn >> 1) + 1) >> 1)) {
                itheta = (isqrt32(8 * (uint32_t)fm + 1) - 1) >> 1;
                fs = itheta + 1;
                fl = itheta * (itheta + 1) >> 1;
            } else {
                itheta = (2 * (qn + 1) - isqrt32(8 * (uint32_t)(ft - fm - 1) + 1)) >> 1;
                fs = qn + 1 - itheta;
                fl = ft - ((qn + 1 - itheta) * (qn + 2 - itheta) >> 1);
            }
            ec.update(fl, fl + fs, ft);
        }
        itheta = (int)((uint32_t)(itheta * 16384) / (uint32_t)qn);
    } else if (stereo) {
        if (*b > 2 << BITRES && ctx.remainingBits > 2 << BITRES) inv = ec.bitLogp(2);
        itheta = 0;
    }
    int qalloc = (int)ec.tellFrac() - tell;
    *b -= qalloc;
    int imid, iside, delta;
    if (itheta == 0) { imid = 32767; iside = 0; *fill &= (1 << B) - 1; delta = -16384; }
    else if (itheta == 16384) { imid = 0; iside = 32767; *fill &= ((1 << B) - 1) << B; delta = 16384; }
    else {
        imid = bitexactCos(itheta);
        iside = bitexactCos(16384 - itheta);
        delta = fracMul16((N - 1) << 7, bitexactLog2tan(iside, imid));
    }
    sc.inv = inv; sc.imid = imid; sc.iside = iside; sc.delta = delta; sc.itheta = itheta; sc.qalloc = qalloc;
}

unsigned CeltDecoder::quantPartition(BandCtx& ctx, float* X, int N, int b, int B, float* lowband, int LM, float gain, int fill) {
    const int i = ctx.i;
    const uint8_t* cache = cacheFor(LM, i);
    int B0 = B;
    unsigned cm = 0;
    if (LM != -1 && b > cache[cache[0]] + 12 && N > 2) {
        SplitCtx sc;
        N >>= 1;
        float* Y = X + N;
        LM -= 1;
        if (B == 1) fill = (fill & 1) | (fill << 1);
        B = (B + 1) >> 1;
        computeTheta(ctx, sc, X, Y, N, &b, B, B0, LM, 0, &fill);
        float mid = (1.f / 32768) * sc.imid, side = (1.f / 32768) * sc.iside;
        int delta = sc.delta;
        if (B0 > 1 && (sc.itheta & 0x3fff)) {
            if (sc.itheta > 8192) delta -= delta >> (4 - LM);
            else delta = imin(0, delta + (N << BITRES >> (5 - LM)));
        }
        int mbits = imax(0, imin(b, (b - delta) / 2));
        int sbits = b - mbits;
        ctx.remainingBits -= sc.qalloc;
        float* nextLowband2 = lowband ? lowband + N : nullptr;
        int32_t rebalance = ctx.remainingBits;
        if (mbits >= sbits) {
            cm = quantPartition(ctx, X, N, mbits, B, lowband, LM, gain * mid, fill);
            rebalance = mbits - (rebalance - ctx.remainingBits);
            if (rebalance > 3 << BITRES && sc.itheta != 0) sbits += rebalance - (3 << BITRES);
            cm |= quantPartition(ctx, Y, N, sbits, B, nextLowband2, LM, gain * side, fill >> B) << (B0 >> 1);
        } else {
            cm = quantPartition(ctx, Y, N, sbits, B, nextLowband2, LM, gain * side, fill >> B) << (B0 >> 1);
            rebalance = sbits - (rebalance - ctx.remainingBits);
            if (rebalance > 3 << BITRES && sc.itheta != 16384) mbits += rebalance - (3 << BITRES);
            cm |= quantPartition(ctx, X, N, mbits, B, lowband, LM, gain * mid, fill);
        }
        return cm;
    }
    int q = bits2pulses(i, LM, b);
    int currBits = pulses2bits(i, LM, q);
    ctx.remainingBits -= currBits;
    while (ctx.remainingBits < 0 && q > 0) {
        ctx.remainingBits += currBits;
        q--;
        currBits = pulses2bits(i, LM, q);
        ctx.remainingBits -= currBits;
    }
    if (q != 0) return algUnquant(X, N, getPulses(q), ctx.spread, B, *ctx.ec, gain);
    unsigned cmMask = (unsigned)(1ul << B) - 1;
    fill &= cmMask;
    if (!fill) { memset(X, 0, sizeof(float) * N); return 0; }
    if (!lowband) {
        for (int j = 0; j < N; j++) { ctx.seed = lcg(ctx.seed); X[j] = (float)((int32_t)ctx.seed >> 20); }
        cm = cmMask;
    } else {
        for (int j = 0; j < N; j++) {
            ctx.seed = lcg(ctx.seed);
            float tmp = (ctx.seed & 0x8000) ? 1.f / 256 : -1.f / 256;
            X[j] = lowband[j] + tmp;
        }
        cm = fill;
    }
    renormalise(X, N, gain);
    return cm;
}

unsigned CeltDecoder::quantBand(BandCtx& ctx, float* X, int N, int b, int B, float* lowband, int LM, float* lowbandOut,
                                float gain, float* scratch, int fill) {
    int N0 = N, NB = N, B0 = B, timeDivide = 0, recombine = 0;
    int longBlocks = B0 == 1;
    unsigned cm = 0;
    int tfChange = ctx.tfChange;
    NB = NB / B;
    if (N == 1) {
        int sign = 0;
        if (ctx.remainingBits >= 1 << BITRES) { sign = (int)ctx.ec->bits(1); ctx.remainingBits -= 1 << BITRES; }
        X[0] = sign ? -1.f : 1.f;
        if (lowbandOut) lowbandOut[0] = X[0];
        return 1;
    }
    if (tfChange > 0) recombine = tfChange;
    if (scratch && lowband && (recombine || ((NB & 1) == 0 && tfChange < 0) || B0 > 1)) {
        memcpy(scratch, lowband, sizeof(float) * N);
        lowband = scratch;
    }
    static const uint8_t bitInterleave[16] = {0, 1, 1, 1, 2, 3, 3, 3, 2, 3, 3, 3, 2, 3, 3, 3};
    for (int k = 0; k < recombine; k++) {
        if (lowband) haar1(lowband, N >> k, 1 << k);
        fill = bitInterleave[fill & 0xF] | bitInterleave[fill >> 4] << 2;
    }
    B >>= recombine;
    NB <<= recombine;
    while ((NB & 1) == 0 && tfChange < 0) {
        if (lowband) haar1(lowband, NB, B);
        fill |= fill << B;
        B <<= 1;
        NB >>= 1;
        timeDivide++;
        tfChange++;
    }
    B0 = B;
    int NB0 = NB;
    if (B0 > 1 && lowband) deinterleaveHadamard(lowband, NB >> recombine, B0 << recombine, longBlocks);
    cm = quantPartition(ctx, X, N, b, B, lowband, LM, gain, fill);
    if (B0 > 1) interleaveHadamard(X, NB >> recombine, B0 << recombine, longBlocks);
    NB = NB0;
    B = B0;
    for (int k = 0; k < timeDivide; k++) {
        B >>= 1;
        NB <<= 1;
        cm |= cm >> B;
        haar1(X, NB, B);
    }
    static const uint8_t bitDeinterleave[16] = {0x00, 0x03, 0x0C, 0x0F, 0x30, 0x33, 0x3C, 0x3F, 0xC0, 0xC3, 0xCC, 0xCF, 0xF0, 0xF3, 0xFC, 0xFF};
    for (int k = 0; k < recombine; k++) {
        cm = bitDeinterleave[cm];
        haar1(X, N0 >> k, 1 << k);
    }
    B <<= recombine;
    if (lowbandOut) {
        float n = std::sqrt((float)N0);
        for (int j = 0; j < N0; j++) lowbandOut[j] = n * X[j];
    }
    cm &= (1 << B) - 1;
    return cm;
}

unsigned CeltDecoder::quantBandStereo(BandCtx& ctx, float* X, float* Y, int N, int b, int B, float* lowband, int LM,
                                      float* lowbandOut, float* scratch, int fill) {
    if (N == 1) {
        float* x = X;
        for (int c = 0; c < 2; c++) {
            int sign = 0;
            if (ctx.remainingBits >= 1 << BITRES) { sign = (int)ctx.ec->bits(1); ctx.remainingBits -= 1 << BITRES; }
            x[0] = sign ? -1.f : 1.f;
            x = Y;
        }
        if (lowbandOut) lowbandOut[0] = X[0];
        return 1;
    }
    int origFill = fill;
    SplitCtx sc;
    computeTheta(ctx, sc, X, Y, N, &b, B, B, LM, 1, &fill);
    float mid = (1.f / 32768) * sc.imid, side = (1.f / 32768) * sc.iside;
    unsigned cm = 0;
    if (N == 2) {
        int mbits = b, sbits = 0;
        if (sc.itheta != 0 && sc.itheta != 16384) sbits = 1 << BITRES;
        mbits -= sbits;
        int c = sc.itheta > 8192;
        ctx.remainingBits -= sc.qalloc + sbits;
        float* x2 = c ? Y : X;
        float* y2 = c ? X : Y;
        int sign = 0;
        if (sbits) sign = (int)ctx.ec->bits(1);
        sign = 1 - 2 * sign;
        cm = quantBand(ctx, x2, N, mbits, B, lowband, LM, lowbandOut, 1.f, scratch, origFill);
        y2[0] = -sign * x2[1];
        y2[1] = sign * x2[0];
        X[0] *= mid; X[1] *= mid; Y[0] *= side; Y[1] *= side;
        float t = X[0]; X[0] = t - Y[0]; Y[0] = t + Y[0];
        t = X[1]; X[1] = t - Y[1]; Y[1] = t + Y[1];
    } else {
        int mbits = imax(0, imin(b, (b - sc.delta) / 2));
        int sbits = b - mbits;
        ctx.remainingBits -= sc.qalloc;
        int32_t rebalance = ctx.remainingBits;
        if (mbits >= sbits) {
            cm = quantBand(ctx, X, N, mbits, B, lowband, LM, lowbandOut, 1.f, scratch, fill);
            rebalance = mbits - (rebalance - ctx.remainingBits);
            if (rebalance > 3 << BITRES && sc.itheta != 0) sbits += rebalance - (3 << BITRES);
            cm |= quantBand(ctx, Y, N, sbits, B, nullptr, LM, nullptr, side, nullptr, fill >> B);
        } else {
            cm = quantBand(ctx, Y, N, sbits, B, nullptr, LM, nullptr, side, nullptr, fill >> B);
            rebalance = sbits - (rebalance - ctx.remainingBits);
            if (rebalance > 3 << BITRES && sc.itheta != 16384) mbits += rebalance - (3 << BITRES);
            cm |= quantBand(ctx, X, N, mbits, B, lowband, LM, lowbandOut, 1.f, scratch, fill);
        }
    }
    if (N != 2) stereoMerge(X, Y, mid, N);
    if (sc.inv) for (int j = 0; j < N; j++) Y[j] = -Y[j];
    return cm;
}

void CeltDecoder::quantAllBands(int start, int end, float* X_, float* Y_, uint8_t* collapse, int* pulses, int shortBlocks,
                                int spread, int dualStereo, int intensity, int* tfRes, int32_t totalBits, int32_t balance,
                                RangeDecoder& ec, int LM, int codedBands) {
    const int16_t* eBands = kEband5ms;
    const int M = 1 << LM;
    const int B = shortBlocks ? M : 1;
    const int C = Y_ ? 2 : 1;
    const int normOffset = M * eBands[start];
    float normBuf[2 * 8 * 100];
    float* norm = normBuf;
    float* norm2 = norm + M * eBands[kNbBands - 1] - normOffset;
    float* lowbandScratch = X_ + M * eBands[kNbBands - 1];
    int lowbandOffset = 0, updateLowband = 1;
    BandCtx ctx;
    ctx.ec = &ec;
    ctx.intensity = intensity;
    ctx.seed = rng;
    ctx.spread = spread;
    ctx.avoidSplitNoise = B > 1;
    for (int i = start; i < end; i++) {
        ctx.i = i;
        int last = i == end - 1;
        float* X = X_ + M * eBands[i];
        float* Y = Y_ ? Y_ + M * eBands[i] : nullptr;
        int N = M * eBands[i + 1] - M * eBands[i];
        int32_t tell = (int32_t)ec.tellFrac();
        if (i != start) balance -= tell;
        int32_t remainingBits = totalBits - tell - 1;
        ctx.remainingBits = remainingBits;
        int b = 0;
        if (i <= codedBands - 1) {
            int32_t currBalance = sdiv(balance, imin(3, codedBands - i));
            b = imax(0, imin(16383, imin(remainingBits + 1, pulses[i] + currBalance)));
        }
        if ((M * eBands[i] - N >= M * eBands[start] || i == start + 1) && (updateLowband || lowbandOffset == 0))
            lowbandOffset = i;
        if (i == start + 1) {
            int n1 = M * (eBands[start + 1] - eBands[start]);
            int n2 = M * (eBands[start + 2] - eBands[start + 1]);
            if (n2 > n1) {
                memmove(&norm[n1], &norm[2 * n1 - n2], sizeof(float) * (n2 - n1));
                if (dualStereo) memmove(&norm2[n1], &norm2[2 * n1 - n2], sizeof(float) * (n2 - n1));
            }
        }
        ctx.tfChange = tfRes[i];
        float* scratch = lowbandScratch;
        if (last) scratch = nullptr;
        int effectiveLowband = -1;
        unsigned xcm, ycm;
        if (lowbandOffset != 0 && (spread != SPREAD_AGGRESSIVE || B > 1 || ctx.tfChange < 0)) {
            effectiveLowband = imax(0, M * eBands[lowbandOffset] - normOffset - N);
            int foldStart = lowbandOffset;
            while (M * eBands[--foldStart] > effectiveLowband + normOffset) {}
            int foldEnd = lowbandOffset - 1;
            while (++foldEnd < i && M * eBands[foldEnd] < effectiveLowband + normOffset + N) {}
            xcm = ycm = 0;
            int fi = foldStart;
            do { xcm |= collapse[fi * C + 0]; ycm |= collapse[fi * C + C - 1]; } while (++fi < foldEnd);
        } else {
            xcm = ycm = (1 << B) - 1;
        }
        if (dualStereo && i == intensity) {
            dualStereo = 0;
            for (int j = 0; j < M * eBands[i] - normOffset; j++) norm[j] = 0.5f * (norm[j] + norm2[j]);
        }
        float* lowband = effectiveLowband != -1 ? norm + effectiveLowband : nullptr;
        float* lowOut = last ? nullptr : norm + M * eBands[i] - normOffset;
        if (dualStereo) {
            xcm = quantBand(ctx, X, N, b / 2, B, lowband, LM, lowOut, 1.f, scratch, xcm);
            ycm = quantBand(ctx, Y, N, b / 2, B, effectiveLowband != -1 ? norm2 + effectiveLowband : nullptr, LM,
                            last ? nullptr : norm2 + M * eBands[i] - normOffset, 1.f, scratch, ycm);
        } else {
            if (Y) xcm = quantBandStereo(ctx, X, Y, N, b, B, lowband, LM, lowOut, scratch, xcm | ycm);
            else xcm = quantBand(ctx, X, N, b, B, lowband, LM, lowOut, 1.f, scratch, xcm | ycm);
            ycm = xcm;
        }
        collapse[i * C + 0] = (uint8_t)xcm;
        collapse[i * C + C - 1] = (uint8_t)ycm;
        balance += pulses[i] + tell;
        updateLowband = b > (N << BITRES);
        ctx.avoidSplitNoise = 0;
    }
    rng = ctx.seed;
}

// ---------------------------------------------------------------- síntese
// IMDCT do CELT: escreve n2 amostras em out[overlap/2 ...] e faz o TDAC na
// janela de sobreposição com o que já estava em out[0 .. overlap/2).
void CeltDecoder::mdctBackward(const float* in, int stride, int n2, float* out) {
    float tmp[960], half[960];
    for (int k = 0; k < n2; k++) tmp[k] = in[k * stride];
    int lm = 0;
    while ((kShort << lm) != n2) lm++;
    imdct_[lm].half(tmp, half);
    float* o = out + kOverlap / 2;
    for (int j = 0; j < n2; j++) o[j] = half[j];
    const float* w = window_;
    for (int i = 0; i < kOverlap / 2; i++) {
        float x1 = out[kOverlap - 1 - i], x2 = out[i];
        out[i] = w[kOverlap - 1 - i] * x2 - w[i] * x1;
        out[kOverlap - 1 - i] = w[i] * x2 + w[kOverlap - 1 - i] * x1;
    }
}

void CeltDecoder::decode(RangeDecoder& ec, int len, float* pcm, int frameSize, int C, int start, int end) {
    const int16_t* eBands = kEband5ms;
    const int CC = CC_;
    int LM = 0;
    while (LM <= kMaxLM && (kShort << LM) != frameSize) LM++;
    if (LM > kMaxLM) return;
    const int M = 1 << LM, N = M * kShort;
    float* decodeMem[2] = {mem_[0], mem_[1]};
    float* outSyn[2] = {mem_[0] + kDecBuf - N, mem_[1] + kDecBuf - N};
    int effEnd = imin(end, kNbBands);

    if (len <= 1) {
        // quadro perdido: decai a energia e sintetiza silêncio
        for (int c = 0; c < CC; c++) memmove(decodeMem[c], decodeMem[c] + N, sizeof(float) * (kDecBuf - N + kOverlap));
        for (int c = 0; c < CC; c++) memset(outSyn[c] + kOverlap / 2, 0, sizeof(float) * N);
        for (int c = 0; c < CC; c++) {
            float m = preemph_[c];
            for (int j = 0; j < N; j++) { float t = outSyn[c][j] + 1e-30f + m; m = PREEMPH * t; pcm[j * CC + c] = t * (1.f / 32768); }
            preemph_[c] = m;
        }
        return;
    }

    if (C == 1) for (int i = 0; i < kNbBands; i++) oldBandE_[i] = std::max(oldBandE_[i], oldBandE_[kNbBands + i]);
    int32_t totalBits = len * 8;
    int tell = ec.tell();
    int silence;
    if (tell >= totalBits) silence = 1;
    else if (tell == 1) silence = ec.bitLogp(15);
    else silence = 0;
    if (silence) { tell = len * 8; ec.nbitsTotal += tell - ec.tell(); }

    float pfGain = 0;
    int pfPitch = 0, pfTapset = 0;
    if (start == 0 && tell + 16 <= totalBits) {
        if (ec.bitLogp(1)) {
            int octave = (int)ec.decodeUint(6);
            pfPitch = (16 << octave) + (int)ec.bits(4 + octave) - 1;
            int qg = (int)ec.bits(3);
            if (ec.tell() + 2 <= totalBits) pfTapset = ec.icdf(kTapsetIcdf, 2);
            pfGain = 0.09375f * (qg + 1);
        }
        tell = ec.tell();
    }
    int isTransient = 0;
    if (LM > 0 && tell + 3 <= totalBits) { isTransient = ec.bitLogp(3); tell = ec.tell(); }
    int shortBlocks = isTransient ? M : 0;
    int intra = tell + 3 <= totalBits ? ec.bitLogp(3) : 0;

    // energia grossa
    {
        const uint8_t* prob = kEProbModel + (LM * 2 + intra) * 42;
        float prev[2] = {0, 0};
        float coef = intra ? 0 : kPredCoef[LM], beta = intra ? kBetaIntra : kBetaCoef[LM];
        int32_t budget = ec.storage * 8;
        for (int i = start; i < end; i++) {
            for (int c = 0; c < C; c++) {
                int qi;
                int32_t t = ec.tell();
                if (budget - t >= 15) {
                    int pi = 2 * imin(i, 20);
                    // Laplace
                    unsigned fs = prob[pi] << 7;
                    int decay = prob[pi + 1] << 6;
                    int val = 0;
                    unsigned fl = 0;
                    unsigned fm = ec.decodeBin(15);
                    if (fm >= fs) {
                        val++;
                        fl = fs;
                        fs = ((32768 - 2 * 16 - fs) * (int32_t)(16384 - decay) >> 15) + 1;
                        while (fs > 1 && fm >= fl + 2 * fs) {
                            fs *= 2;
                            fl += fs;
                            fs = ((fs - 2) * (int32_t)decay) >> 15;
                            fs += 1;
                            val++;
                        }
                        if (fs <= 1) {
                            int di = (fm - fl) >> 1;
                            val += di;
                            fl += 2 * di;
                        }
                        if (fm < fl + fs) val = -val; else fl += fs;
                    }
                    ec.update(fl, fl + fs < 32768 ? fl + fs : 32768, 32768);
                    qi = val;
                } else if (budget - t >= 2) {
                    qi = ec.icdf(kSmallEnergyIcdf, 2);
                    qi = (qi >> 1) ^ -(qi & 1);
                } else if (budget - t >= 1) {
                    qi = -ec.bitLogp(1);
                } else qi = -1;
                float q = (float)qi;
                float& e = oldBandE_[i + c * kNbBands];
                e = std::max(-9.f, e);
                float tmp = coef * e + prev[c] + q;
                e = tmp;
                prev[c] = prev[c] + q - beta * q;
            }
        }
    }

    // tf_decode
    int tfRes[kNbBands];
    {
        uint32_t budget = ec.storage * 8;
        uint32_t t = ec.tell();
        int logp = isTransient ? 2 : 4;
        int tfSelectRsv = LM > 0 && t + logp + 1 <= budget;
        budget -= tfSelectRsv;
        int tfChanged = 0, curr = 0;
        for (int i = start; i < end; i++) {
            if (t + logp <= budget) {
                curr ^= ec.bitLogp(logp);
                t = ec.tell();
                tfChanged |= curr;
            }
            tfRes[i] = curr;
            logp = isTransient ? 4 : 5;
        }
        int tfSelect = 0;
        if (tfSelectRsv && kTfSelect[LM][4 * isTransient + 0 + tfChanged] != kTfSelect[LM][4 * isTransient + 2 + tfChanged])
            tfSelect = ec.bitLogp(1);
        for (int i = start; i < end; i++) tfRes[i] = kTfSelect[LM][4 * isTransient + 2 * tfSelect + tfRes[i]];
    }

    tell = ec.tell();
    int spread = SPREAD_NORMAL;
    if (tell + 4 <= totalBits) spread = ec.icdf(kSpreadIcdf, 5);

    int cap[kNbBands];
    for (int i = 0; i < kNbBands; i++) {
        int Nb = (eBands[i + 1] - eBands[i]) << LM;
        cap[i] = (kCacheCaps50[kNbBands * (2 * LM + C - 1) + i] + 64) * C * Nb >> 2;
    }
    int offsets[kNbBands] = {};
    int dynallocLogp = 6;
    totalBits <<= BITRES;
    int32_t tellf = (int32_t)ec.tellFrac();
    for (int i = start; i < end; i++) {
        int width = C * (eBands[i + 1] - eBands[i]) << LM;
        int quanta = imin(width << BITRES, imax(6 << BITRES, width));
        int loopLogp = dynallocLogp;
        int boost = 0;
        while (tellf + (loopLogp << BITRES) < totalBits && boost < cap[i]) {
            int flag = ec.bitLogp(loopLogp);
            tellf = (int32_t)ec.tellFrac();
            if (!flag) break;
            boost += quanta;
            totalBits -= quanta;
            loopLogp = 1;
        }
        offsets[i] = boost;
        if (boost > 0) dynallocLogp = imax(2, dynallocLogp - 1);
    }
    int allocTrim = tellf + (6 << BITRES) <= totalBits ? ec.icdf(kTrimIcdf, 7) : 5;
    int32_t bits = (((int32_t)len * 8) << BITRES) - (int32_t)ec.tellFrac() - 1;
    int antiCollapseRsv = isTransient && LM >= 2 && bits >= ((LM + 2) << BITRES) ? (1 << BITRES) : 0;
    bits -= antiCollapseRsv;
    int pulses[kNbBands] = {}, fineQuant[kNbBands] = {}, finePriority[kNbBands] = {};
    int intensity = 0, dualStereo = 0;
    int32_t balance = 0;
    int codedBands = computeAllocation(start, end, offsets, cap, allocTrim, &intensity, &dualStereo, bits, &balance,
                                       pulses, fineQuant, finePriority, C, LM, ec);
    // energia fina
    for (int i = start; i < end; i++) {
        if (fineQuant[i] <= 0) continue;
        for (int c = 0; c < C; c++) {
            int q2 = (int)ec.bits(fineQuant[i]);
            float offset = (q2 + .5f) * (1 << (14 - fineQuant[i])) * (1.f / 16384) - .5f;
            oldBandE_[i + c * kNbBands] += offset;
        }
    }
    for (int c = 0; c < CC; c++) memmove(decodeMem[c], decodeMem[c] + N, sizeof(float) * (kDecBuf - N + kOverlap));

    uint8_t collapse[2 * kNbBands];
    float X[2 * 960];
    memset(X, 0, sizeof(X));
    quantAllBands(start, end, X, C == 2 ? X + N : nullptr, collapse, pulses, shortBlocks, spread, dualStereo, intensity,
                  tfRes, len * (8 << BITRES) - antiCollapseRsv, balance, ec, LM, codedBands);
    int antiCollapseOn = antiCollapseRsv > 0 ? (int)ec.bits(1) : 0;
    // energia final (bits restantes)
    {
        int bitsLeft = len * 8 - ec.tell();
        for (int prio = 0; prio < 2; prio++)
            for (int i = start; i < end && bitsLeft >= C; i++) {
                if (fineQuant[i] >= MAX_FINE_BITS || finePriority[i] != prio) continue;
                for (int c = 0; c < C; c++) {
                    int q2 = (int)ec.bits(1);
                    float offset = (q2 - .5f) * (1 << (14 - fineQuant[i] - 1)) * (1.f / 16384);
                    oldBandE_[i + c * kNbBands] += offset;
                    bitsLeft--;
                }
            }
    }
    if (antiCollapseOn) {
        uint32_t seed = rng;
        for (int i = start; i < end; i++) {
            int N0 = eBands[i + 1] - eBands[i];
            int depth = (int)((uint32_t)(1 + pulses[i]) / (uint32_t)(eBands[i + 1] - eBands[i])) >> LM;
            float thresh = .5f * std::exp2(-.125f * depth);
            float sqrt1 = 1.f / std::sqrt((float)(N0 << LM));
            for (int c = 0; c < C; c++) {
                float p1 = oldLogE_[c * kNbBands + i], p2 = oldLogE2_[c * kNbBands + i];
                if (C == 1) { p1 = std::max(p1, oldLogE_[kNbBands + i]); p2 = std::max(p2, oldLogE2_[kNbBands + i]); }
                float Ediff = std::max(0.f, oldBandE_[c * kNbBands + i] - std::min(p1, p2));
                float r = 2.f * std::exp2(-Ediff);
                if (LM == 3) r *= 1.41421356f;
                r = std::min(thresh, r) * sqrt1;
                float* Xc = X + c * N + (eBands[i] << LM);
                int renorm = 0;
                for (int k = 0; k < 1 << LM; k++) {
                    if (!(collapse[i * C + c] & 1 << k)) {
                        for (int j = 0; j < N0; j++) { seed = lcg(seed); Xc[(j << LM) + k] = (seed & 0x8000) ? r : -r; }
                        renorm = 1;
                    }
                }
                if (renorm) renormalise(Xc, N0 << LM, 1.f);
            }
        }
    }
    if (silence) for (int i = 0; i < C * kNbBands; i++) oldBandE_[i] = -28.f;

    // síntese
    {
        int B = isTransient ? M : 1;
        int NB = isTransient ? kShort : kShort << LM;
        float freq[960], freq2[960];
        auto denorm = [&](const float* Xc, float* f, const float* bandE) {
            int s = start, e = effEnd, bound = M * eBands[effEnd];
            if (silence) { bound = 0; s = e = 0; }
            for (int i = 0; i < M * eBands[s]; i++) f[i] = 0;
            for (int i = s; i < e; i++) {
                float g = std::exp2(std::min(32.f, bandE[i] + kEmeans[i]));
                for (int j = M * eBands[i]; j < M * eBands[i + 1]; j++) f[j] = Xc[j] * g;
            }
            for (int i = bound; i < N; i++) f[i] = 0;
        };
        if (CC == 2 && C == 1) {
            denorm(X, freq, oldBandE_);
            memcpy(freq2, freq, sizeof(float) * N);
            for (int b = 0; b < B; b++) mdctBackward(freq2 + b, B, NB, outSyn[0] + NB * b);
            for (int b = 0; b < B; b++) mdctBackward(freq + b, B, NB, outSyn[1] + NB * b);
        } else if (CC == 1 && C == 2) {
            denorm(X, freq, oldBandE_);
            denorm(X + N, freq2, oldBandE_ + kNbBands);
            for (int i = 0; i < N; i++) freq[i] = 0.5f * freq[i] + 0.5f * freq2[i];
            for (int b = 0; b < B; b++) mdctBackward(freq + b, B, NB, outSyn[0] + NB * b);
        } else {
            for (int c = 0; c < CC; c++) {
                denorm(X + c * N, freq, oldBandE_ + c * kNbBands);
                for (int b = 0; b < B; b++) mdctBackward(freq + b, B, NB, outSyn[c] + NB * b);
            }
        }
    }

    // pós-filtro de pitch
    for (int c = 0; c < CC; c++) {
        pfPeriod_ = imax(pfPeriod_, COMBFILTER_MINPERIOD);
        pfPeriodOld_ = imax(pfPeriodOld_, COMBFILTER_MINPERIOD);
        combFilter(outSyn[c], outSyn[c], pfPeriodOld_, pfPeriod_, kShort, pfGainOld_, pfGain_, pfTapsetOld_, pfTapset_,
                   window_, kOverlap);
        if (LM != 0)
            combFilter(outSyn[c] + kShort, outSyn[c] + kShort, pfPeriod_, pfPitch, N - kShort, pfGain_, pfGain,
                       pfTapset_, pfTapset, window_, kOverlap);
    }
    pfPeriodOld_ = pfPeriod_; pfGainOld_ = pfGain_; pfTapsetOld_ = pfTapset_;
    pfPeriod_ = pfPitch; pfGain_ = pfGain; pfTapset_ = pfTapset;
    if (LM != 0) { pfPeriodOld_ = pfPeriod_; pfGainOld_ = pfGain_; pfTapsetOld_ = pfTapset_; }

    if (C == 1) memcpy(&oldBandE_[kNbBands], oldBandE_, sizeof(float) * kNbBands);
    if (!isTransient) {
        memcpy(oldLogE2_, oldLogE_, sizeof(oldLogE_));
        memcpy(oldLogE_, oldBandE_, sizeof(oldBandE_));
    } else {
        for (int i = 0; i < 2 * kNbBands; i++) oldLogE_[i] = std::min(oldLogE_[i], oldBandE_[i]);
    }
    float maxBg = imin(160, M) * 0.001f;
    for (int i = 0; i < 2 * kNbBands; i++) background_[i] = std::min(background_[i] + maxBg, oldBandE_[i]);
    for (int c = 0; c < 2; c++) {
        for (int i = 0; i < start; i++) { oldBandE_[c * kNbBands + i] = 0; oldLogE_[c * kNbBands + i] = oldLogE2_[c * kNbBands + i] = -28.f; }
        for (int i = end; i < kNbBands; i++) { oldBandE_[c * kNbBands + i] = 0; oldLogE_[c * kNbBands + i] = oldLogE2_[c * kNbBands + i] = -28.f; }
    }
    rng = ec.rng;

    // de-ênfase
    for (int c = 0; c < CC; c++) {
        float m = preemph_[c];
        const float* x = outSyn[c];
        for (int j = 0; j < N; j++) {
            float t = x[j] + 1e-30f + m;
            m = PREEMPH * t;
            pcm[j * CC + c] = t * (1.f / 32768);
        }
        preemph_[c] = m;
    }
}

} // namespace pm
