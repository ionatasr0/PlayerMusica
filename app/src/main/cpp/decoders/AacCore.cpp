#include "AacCore.h"
#include <cmath>
#include <cstring>
#include <algorithm>

namespace pm {

#include "aac_tables.inc"

const int AacCore::kRates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
static const uint8_t kTnsMaxBandsLong[13] = {31, 31, 34, 40, 42, 51, 46, 46, 42, 42, 42, 39, 39};
static const uint8_t kTnsMaxBandsShort[13] = {9, 9, 10, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14};

static double besselI0(double x) {
    double s = 1, t = 1;
    for (int k = 1; k < 50; k++) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; if (t < 1e-20 * s) break; }
    return s;
}

// Janela Kaiser-Bessel derivada, metade ascendente (n/2 valores).
static void kbdWindow(float* w, int n, double alpha) {
    const int h = n / 2;
    std::vector<double> k(h + 1);
    double sum = 0;
    for (int j = 0; j <= h; j++) {
        double x = 2.0 * j / h - 1.0;
        k[j] = besselI0(M_PI * alpha * std::sqrt(std::max(0.0, 1.0 - x * x)));
        sum += k[j];
    }
    double acc = 0;
    for (int j = 0; j < h; j++) { acc += k[j]; w[j] = (float)std::sqrt(acc / sum); }
}

AacCore::AacCore() {
    for (int cb = 0; cb < 12; cb++) {
        std::vector<Huffman::Code> codes;
        for (int i = 0; i < kAacHcbSize[cb]; i++) codes.push_back({kAacHcb[cb][i][0], (int)kAacHcb[cb][i][1], i});
        hcb_[cb].build(codes, 9);
    }
    for (int i = 0; i < 8192; i++) pow43_[i] = (float)std::pow((double)i, 4.0 / 3.0);
    for (int i = 0; i < 1024; i++) sineLong_[i] = (float)std::sin(M_PI / 2048 * (i + 0.5));
    for (int i = 0; i < 128; i++) sineShort_[i] = (float)std::sin(M_PI / 256 * (i + 0.5));
    kbdWindow(kbdLong_, 2048, 4.0);
    kbdWindow(kbdShort_, 256, 6.0);
    // x = (2/N) Σ X cos(...), saída em escala de 16 bits → divide por 32768
    imdctLong_.init(2048, 2.0 / 2048 / 32768.0);
    imdctShort_.init(256, 2.0 / 256 / 32768.0);
}

bool AacCore::configure(int objectType, int rateIndex, int channelConfig, std::string* error) {
    if (objectType != 2) {
        *error = objectType == 1 ? "AAC Main não suportado (só LC/HE)" : "perfil AAC não suportado (" + std::to_string(objectType) + ")";
        return false;
    }
    if (rateIndex < 0 || rateIndex > 12) { *error = "taxa AAC inválida"; return false; }
    if (channelConfig < 1 || channelConfig > 7) { *error = "configuração de canais AAC não suportada"; return false; }
    objectType_ = objectType;
    rateIndex_ = rateIndex;
    rate_ = kRates[rateIndex];
    channelConfig_ = channelConfig;
    // ordem dos elementos → posição WAV (FL FR FC LFE BL BR SL SR)
    switch (channelConfig) {
        case 1: outMap_ = {0}; break;
        case 2: outMap_ = {0, 1}; break;
        case 3: outMap_ = {2, 0, 1}; break;
        case 4: outMap_ = {2, 0, 1, 3}; break;
        case 5: outMap_ = {2, 0, 1, 3, 4}; break;
        case 6: outMap_ = {2, 0, 1, 4, 5, 3}; break;
        case 7: outMap_ = {2, 0, 1, 6, 7, 4, 5, 3}; break;
    }
    static const std::vector<int> layouts[8] = {
        {}, {0}, {1}, {0, 1}, {0, 1, 0}, {0, 1, 1}, {0, 1, 1, 3}, {0, 1, 1, 1, 3}};
    layout_ = layouts[channelConfig];
    outChannels_ = (int)outMap_.size();
    ch_.assign(outChannels_, Channel());
    sbrOn_ = psOut_ = false;
    sbrUnit_.clear();
    return true;
}

void AacCore::enableSbr(bool on, bool ps) {
    sbrUnit_.clear();
    sbrOn_ = on;
    psOut_ = on && ps && channelConfig_ == 1;
    outChannels_ = (int)outMap_.size() + (psOut_ ? 1 : 0);
    if (!on) return;
    coreBuf_.assign(outMap_.size() * 1024, 0.0f);
    for (int t : layout_) {
        sbrUnit_.emplace_back(new AacSbr(2 * rate_, t == 1));
        if (psOut_) sbrUnit_.back()->enablePs(true);
    }
}

bool AacCore::psSeen() const {
    for (auto& u : sbrUnit_) if (u->psSeen()) return true;
    return false;
}

static int rateToIndex(int rate) {
    // faixas da norma (tabela 4.68)
    static const int lim[12] = {92017, 75132, 55426, 46009, 37566, 27713, 23004, 18783, 13856, 11502, 9391, 0};
    for (int i = 0; i < 12; i++) if (rate >= lim[i]) return i;
    return 11;
}

bool AacCore::configure(const uint8_t* asc, size_t len, std::string* error) {
    BitBuf br(asc, len);
    auto readAot = [&]() { int a = (int)br.get(5); if (a == 31) a = 32 + (int)br.get(6); return a; };
    auto readRate = [&](int* idx) {
        int i = (int)br.get(4);
        if (i == 15) { int r = (int)br.get(24); *idx = rateToIndex(r); return r; }
        *idx = i;
        return i < 13 ? kRates[i] : 0;
    };
    int aot = readAot();
    int idx = 0;
    int rate = readRate(&idx);
    int chcfg = (int)br.get(4);
    sbr_ = psSig_ = false;
    if (aot == 5 || aot == 29) {
        sbr_ = true;
        psSig_ = aot == 29;
        int extIdx; readRate(&extIdx);
        aot = readAot();
    }
    if (aot == 2) {
        if (br.get1()) { *error = "AAC com quadros de 960 amostras não suportado"; return false; }
        if (br.get1()) br.get(14);
        br.get1();
        if (chcfg == 0) {
            // PCE no ASC: conta canais de forma simples (só estéreo/mono comuns)
            *error = "AAC com PCE no cabeçalho não suportado";
            return false;
        }
        if (!sbr_ && br.bitsLeft() >= 16) {
            if (br.get(11) == 0x2b7) {
                int ext = readAot();
                if (ext == 5 && br.get1()) {
                    sbr_ = true;
                    int extIdx; readRate(&extIdx);
                    if (br.bitsLeft() >= 12 && br.get(11) == 0x548) psSig_ = br.get1();
                }
            }
        }
    }
    (void)rate;
    if (idx > 12) { *error = "taxa AAC inválida"; return false; }
    return configure(aot, idx, chcfg, error);
}

void AacCore::reset() {
    for (auto& c : ch_) { memset(c.overlap, 0, sizeof(c.overlap)); c.prevShape = 0; }
    for (auto& u : sbrUnit_) u->flush();
}

bool AacCore::readIcsInfo(BitBuf& br, Ics& ics) {
    br.get1();                                  // reservado
    ics.windowSequence = (int)br.get(2);
    ics.windowShape = br.get1();
    if (ics.windowSequence == EIGHT_SHORT) {
        ics.maxSfb = (int)br.get(4);
        int grouping = (int)br.get(7);
        ics.numWindows = 8;
        ics.numGroups = 1;
        ics.groupLen[0] = 1;
        for (int i = 0; i < 7; i++) {
            if (grouping & (1 << (6 - i))) ics.groupLen[ics.numGroups - 1]++;
            else ics.groupLen[ics.numGroups++] = 1;
        }
        ics.numSwb = kAacSwbShortCount[std::min(rateIndex_, 11)];
        ics.swb = kAacSwbShort[std::min(rateIndex_, 11)];
    } else {
        ics.maxSfb = (int)br.get(6);
        ics.numWindows = 1;
        ics.numGroups = 1;
        ics.groupLen[0] = 1;
        ics.numSwb = kAacSwbLongCount[std::min(rateIndex_, 11)];
        ics.swb = kAacSwbLong[std::min(rateIndex_, 11)];
        if (br.get1()) return false;            // predição (AAC Main/LTP): não suportado
    }
    return ics.maxSfb <= ics.numSwb;
}

bool AacCore::decodeIcs(BitBuf& br, Channel& ch, bool commonWindow) {
    int globalGain = (int)br.get(8);
    if (!commonWindow && !readIcsInfo(br, ch.ics)) return false;
    Ics& ics = ch.ics;
    const bool eight = ics.windowSequence == EIGHT_SHORT;

    // section_data
    const int sbits = eight ? 3 : 5, esc = (1 << sbits) - 1;
    for (int g = 0; g < ics.numGroups; g++) {
        int k = 0;
        while (k < ics.maxSfb) {
            int cb = (int)br.get(4);
            if (cb == 12) return false;
            int len = 0, inc;
            do { inc = (int)br.get(sbits); len += inc; if (br.overrun()) return false; } while (inc == esc);
            if (k + len > ics.maxSfb) return false;
            for (int i = 0; i < len; i++) ch.cb[g][k + i] = (uint8_t)cb;
            k += len;
        }
        for (int i = ics.maxSfb; i < 64; i++) ch.cb[g][i] = 0;
    }

    // scale_factor_data
    int sf = globalGain, noise = globalGain - 90, is = 0;
    bool noiseFirst = true;
    for (int g = 0; g < ics.numGroups; g++) {
        for (int b = 0; b < ics.maxSfb; b++) {
            int cb = ch.cb[g][b];
            if (cb == ZERO_HCB) { ch.sf[g][b] = 0; continue; }
            if (cb == INTENSITY_HCB || cb == INTENSITY_HCB2) {
                is += hcb_[0].decode(br) - 60;
                ch.sf[g][b] = is;
            } else if (cb == NOISE_HCB) {
                if (noiseFirst) { noise += (int)br.get(9) - 256; noiseFirst = false; }
                else noise += hcb_[0].decode(br) - 60;
                ch.sf[g][b] = noise;
            } else {
                sf += hcb_[0].decode(br) - 60;
                if (sf < 0 || sf > 255) return false;
                ch.sf[g][b] = sf;
            }
        }
    }

    // pulse_data
    int numPulse = 0, pulsePos[4] = {}, pulseAmp[4] = {};
    if (br.get1()) {
        if (eight) return false;
        numPulse = (int)br.get(2) + 1;
        int startSfb = (int)br.get(6);
        if (startSfb >= ics.numSwb) return false;
        int k = ics.swb[startSfb];
        for (int i = 0; i < numPulse; i++) {
            k += (int)br.get(5);
            pulsePos[i] = k;
            pulseAmp[i] = (int)br.get(4);
        }
        if (k >= 1024) return false;
    }

    // tns_data
    Tns& tns = ch.tns;
    tns.present = br.get1();
    if (tns.present) {
        for (int w = 0; w < ics.numWindows; w++) {
            tns.nFilt[w] = (int)br.get(eight ? 1 : 2);
            if (!tns.nFilt[w]) continue;
            int coefRes = br.get1();
            for (int f = 0; f < tns.nFilt[w]; f++) {
                tns.length[w][f] = (int)br.get(eight ? 4 : 6);
                int order = (int)br.get(eight ? 3 : 5);
                if (order > (eight ? 7 : 12)) return false;
                tns.order[w][f] = order;
                if (!order) continue;
                tns.direction[w][f] = br.get1();
                int compress = br.get1();
                int r = coefRes + 3;
                int bits = r - compress;
                double iq = ((1 << (r - 1)) - 0.5) / (M_PI / 2), iqm = ((1 << (r - 1)) + 0.5) / (M_PI / 2);
                for (int i = 0; i < order; i++) {
                    int v = (int)br.get(bits);
                    if (v & (1 << (bits - 1))) v -= 1 << bits;
                    tns.coef[w][f][i] = (float)std::sin(v / (v >= 0 ? iq : iqm));
                }
            }
        }
    }

    if (br.get1()) return false;                // gain_control (perfil SSR)
    return readSpectral(br, ch, pulsePos, pulseAmp, numPulse);
}

bool AacCore::readSpectral(BitBuf& br, Channel& ch, const int* pulsePos, const int* pulseAmp, int numPulse) {
    Ics& ics = ch.ics;
    float* spec = ch.spec;
    memset(spec, 0, sizeof(ch.spec));
    int q[1024];
    int groupStart = 0;   // primeira janela do grupo
    for (int g = 0; g < ics.numGroups; g++) {
        for (int b = 0; b < ics.maxSfb; b++) {
            const int cb = ch.cb[g][b];
            const int start = ics.swb[b], end = ics.swb[b + 1];
            for (int w = 0; w < ics.groupLen[g]; w++) {
                float* s = spec + (groupStart + w) * 128 + start;
                const int width = end - start;
                if (cb == ZERO_HCB || cb == INTENSITY_HCB || cb == INTENSITY_HCB2) continue;
                if (cb == NOISE_HCB) {
                    float e = 0;
                    for (int i = 0; i < width; i++) {
                        rng_ = rng_ * 1664525u + 1013904223u;
                        s[i] = (float)(int32_t)rng_;
                        e += s[i] * s[i];
                    }
                    // PNS já usa energia relativa ao ganho global - 90.
                    // O deslocamento de 100 das bandas espectrais não se aplica.
                    const float scale = (float)(std::exp2(0.25 * ch.sf[g][b]) /
                                                std::sqrt(std::max(e, 1e-30f)));
                    for (int i = 0; i < width; i++) s[i] *= scale;
                    continue;
                }
                const Huffman& h = hcb_[cb];
                const bool unsig = cb >= 3 && cb != 5 && cb != 6;
                int* qq = q;
                if (cb <= 4) {
                    for (int i = 0; i < width; i += 4) {
                        int idx = h.decode(br);
                        if (idx < 0) return false;
                        int v[4];
                        if (cb <= 2) { v[0] = idx / 27 - 1; v[1] = (idx / 9) % 3 - 1; v[2] = (idx / 3) % 3 - 1; v[3] = idx % 3 - 1; }
                        else {
                            v[0] = idx / 27; v[1] = (idx / 9) % 3; v[2] = (idx / 3) % 3; v[3] = idx % 3;
                            for (int j = 0; j < 4; j++) if (v[j] && br.get1()) v[j] = -v[j];
                        }
                        for (int j = 0; j < 4; j++) qq[i + j] = v[j];
                    }
                } else {
                    const int mod = cb <= 6 ? 9 : cb <= 8 ? 8 : cb <= 10 ? 13 : 17;
                    const int off = cb <= 6 ? 4 : 0;
                    for (int i = 0; i < width; i += 2) {
                        int idx = h.decode(br);
                        if (idx < 0) return false;
                        int v[2] = {idx / mod - off, idx % mod - off};
                        if (unsig) for (int j = 0; j < 2; j++) if (v[j] && br.get1()) v[j] = -v[j];
                        if (cb == ESC_HCB) {
                            for (int j = 0; j < 2; j++) {
                                int a = v[j] < 0 ? -v[j] : v[j];
                                if (a != 16) continue;
                                int n = 0;
                                while (br.get1()) { if (++n > 8) return false; }
                                a = (1 << (n + 4)) + (int)br.get(n + 4);
                                v[j] = v[j] < 0 ? -a : a;
                            }
                        }
                        qq[i] = v[0]; qq[i + 1] = v[1];
                    }
                }
                (void)unsig;
                // pulsos (só janelas longas): somam à magnitude quantizada
                if (numPulse) {
                    for (int p = 0; p < numPulse; p++) {
                        int pos = pulsePos[p] - start;
                        if (pos < 0 || pos >= width) continue;
                        if (qq[pos] >= 0) qq[pos] += pulseAmp[p]; else qq[pos] -= pulseAmp[p];
                    }
                }
                const float gain = (float)std::pow(2.0, 0.25 * (ch.sf[g][b] - 100));
                for (int i = 0; i < width; i++) {
                    int v = qq[i];
                    if (!v) { s[i] = 0; continue; }
                    int a = v < 0 ? -v : v;
                    if (a > 8191) a = 8191;
                    float x = pow43_[a] * gain;
                    s[i] = v < 0 ? -x : x;
                }
                if (br.overrun()) return false;
            }
        }
        groupStart += ics.groupLen[g];
    }
    return !br.overrun();
}

void AacCore::applyMs(Channel& l, Channel& r, const uint8_t msUsed[8][64], int msPresent) {
    const Ics& ics = l.ics;
    int win = 0;
    for (int g = 0; g < ics.numGroups; g++) {
        for (int b = 0; b < ics.maxSfb; b++) {
            if (!(msPresent == 2 || msUsed[g][b])) continue;
            if (l.cb[g][b] >= NOISE_HCB || r.cb[g][b] >= NOISE_HCB) continue;
            for (int w = 0; w < ics.groupLen[g]; w++) {
                float* a = l.spec + (win + w) * 128 + ics.swb[b];
                float* c = r.spec + (win + w) * 128 + ics.swb[b];
                for (int i = 0; i < ics.swb[b + 1] - ics.swb[b]; i++) {
                    float m = a[i], s = c[i];
                    a[i] = m + s; c[i] = m - s;
                }
            }
        }
        win += ics.groupLen[g];
    }
}

void AacCore::applyIntensity(Channel& l, Channel& r, const uint8_t msUsed[8][64], int msPresent) {
    const Ics& ics = r.ics;
    int win = 0;
    for (int g = 0; g < ics.numGroups; g++) {
        for (int b = 0; b < ics.maxSfb; b++) {
            int cb = r.cb[g][b];
            if (cb != INTENSITY_HCB && cb != INTENSITY_HCB2) continue;
            float c = cb == INTENSITY_HCB ? 1.f : -1.f;
            if (msPresent == 1 && msUsed[g][b]) c = -c;
            float scale = c * (float)std::pow(2.0, -0.25 * r.sf[g][b]);
            for (int w = 0; w < ics.groupLen[g]; w++) {
                const float* a = l.spec + (win + w) * 128 + ics.swb[b];
                float* d = r.spec + (win + w) * 128 + ics.swb[b];
                for (int i = 0; i < ics.swb[b + 1] - ics.swb[b]; i++) d[i] = a[i] * scale;
            }
        }
        win += ics.groupLen[g];
    }
}

void AacCore::applyTns(Channel& ch) {
    const Ics& ics = ch.ics;
    const Tns& tns = ch.tns;
    if (!tns.present) return;
    const bool eight = ics.windowSequence == EIGHT_SHORT;
    const int maxBands = std::min<int>(eight ? kTnsMaxBandsShort[rateIndex_] : kTnsMaxBandsLong[rateIndex_], ics.maxSfb);
    for (int w = 0; w < ics.numWindows; w++) {
        float* spec = ch.spec + w * 128;
        int bottom = ics.numSwb;
        for (int f = 0; f < tns.nFilt[w]; f++) {
            int top = bottom;
            bottom = std::max(top - tns.length[w][f], 0);
            int order = tns.order[w][f];
            if (!order) continue;
            // coeficientes de reflexão → LPC
            float lpc[32] = {}, tmp[32];
            for (int m = 1; m <= order; m++) {
                float k = tns.coef[w][f][m - 1];
                for (int i = 1; i < m; i++) tmp[i] = lpc[i] + k * lpc[m - i];
                for (int i = 1; i < m; i++) lpc[i] = tmp[i];
                lpc[m] = k;
            }
            int start = ics.swb[std::min(bottom, maxBands)];
            int end = ics.swb[std::min(top, maxBands)];
            int size = end - start;
            if (size <= 0) continue;
            int inc = 1;
            if (tns.direction[w][f]) { inc = -1; start = end - 1; }
            // filtro só-polos aplicado no espectro
            for (int m = 0, p = start; m < size; m++, p += inc)
                for (int i = 1; i <= std::min(m, order); i++)
                    spec[p] -= spec[p - i * inc] * lpc[i];
        }
    }
}

void AacCore::filterbank(Channel& ch, float* out, int stride) {
    const Ics& ics = ch.ics;
    const float* lPrev = ch.prevShape ? kbdLong_ : sineLong_;
    const float* lCur = ics.windowShape ? kbdLong_ : sineLong_;
    const float* sPrev = ch.prevShape ? kbdShort_ : sineShort_;
    const float* sCur = ics.windowShape ? kbdShort_ : sineShort_;
    float* b = buf_;
    float* ov = ch.overlap;

    if (ics.windowSequence == EIGHT_SHORT) {
        memset(b, 0, sizeof(buf_));
        for (int w = 0; w < 8; w++) {
            imdctShort_.full(ch.spec + w * 128, tmp_);
            const float* rise = w == 0 ? sPrev : sCur;
            float* d = b + 448 + w * 128;
            for (int i = 0; i < 128; i++) {
                d[i] += tmp_[i] * rise[i];
                d[128 + i] += tmp_[128 + i] * sCur[127 - i];
            }
        }
    } else {
        imdctLong_.full(ch.spec, b);
        if (ics.windowSequence == LONG_STOP) {
            for (int i = 0; i < 448; i++) b[i] = 0;
            for (int i = 0; i < 128; i++) b[448 + i] *= sPrev[i];
        } else {
            for (int i = 0; i < 1024; i++) b[i] *= lPrev[i];
        }
        if (ics.windowSequence == LONG_START) {
            for (int i = 0; i < 128; i++) b[1472 + i] *= sCur[127 - i];
            for (int i = 1600; i < 2048; i++) b[i] = 0;
        } else {
            for (int i = 0; i < 1024; i++) b[1024 + i] *= lCur[1023 - i];
        }
    }
    for (int i = 0; i < 1024; i++) out[i * stride] = b[i] + ov[i];
    memcpy(ov, b + 1024, sizeof(float) * 1024);
    ch.prevShape = ics.windowShape;
}

bool AacCore::skipPce(BitBuf& br) {
    br.get(4 + 2 + 4);
    int nf = (int)br.get(4), ns = (int)br.get(4), nb = (int)br.get(4), nl = (int)br.get(2), na = (int)br.get(3), nc = (int)br.get(4);
    if (br.get1()) br.get(4);
    if (br.get1()) br.get(4);
    if (br.get1()) br.get(3);
    br.skip(nf * 5 + ns * 5 + nb * 5 + nl * 4 + na * 4 + nc * 5);
    br.align();
    br.skip((int)br.get(8) * 8);
    return !br.overrun();
}

bool AacCore::decode(const uint8_t* data, size_t len, float* out) {
    const int nch = (int)outMap_.size();          // canais do núcleo
    const bool sbr = sbrOn_ && out;
    float* const dst = sbr ? coreBuf_.data() : out;
    BitBuf br(data, len);
    int next = 0, elem = 0;
    bool ok = true;
    uint8_t msUsed[8][64];
    while (ok) {
        if (br.bitsLeft() < 3) break;
        int id = (int)br.get(3);
        if (id == 7) break;                         // END
        switch (id) {
            case 0: case 3: {                       // SCE, LFE
                br.get(4);
                if (next >= nch) { ok = false; break; }
                Channel& c = ch_[next];
                if (!decodeIcs(br, c, false)) { ok = false; break; }
                elem++;
                if (!out) { ++next; break; }
                applyTns(c);
                if (sbr) filterbank(c, dst + next * 1024, 1);
                else filterbank(c, out + outMap_[next], nch);
                next++;
                break;
            }
            case 1: {                               // CPE
                br.get(4);
                if (next + 1 >= nch) { ok = false; break; }
                Channel& l = ch_[next];
                Channel& r = ch_[next + 1];
                int common = br.get1();
                int msPresent = 0;
                if (common) {
                    if (!readIcsInfo(br, l.ics)) { ok = false; break; }
                    r.ics = l.ics;
                    msPresent = (int)br.get(2);
                    if (msPresent == 3) { ok = false; break; }
                    if (msPresent == 1)
                        for (int g = 0; g < l.ics.numGroups; g++)
                            for (int b = 0; b < l.ics.maxSfb; b++) msUsed[g][b] = (uint8_t)br.get1();
                }
                if (!decodeIcs(br, l, common) || !decodeIcs(br, r, common)) { ok = false; break; }
                elem++;
                if (!out) { next += 2; break; }
                if (common) {
                    if (msPresent) applyMs(l, r, msUsed, msPresent);
                    applyIntensity(l, r, msUsed, msPresent);
                }
                applyTns(l);
                applyTns(r);
                if (sbr) {
                    filterbank(l, dst + next * 1024, 1);
                    filterbank(r, dst + (next + 1) * 1024, 1);
                } else {
                    filterbank(l, out + outMap_[next], nch);
                    filterbank(r, out + outMap_[next + 1], nch);
                }
                next += 2;
                break;
            }
            case 4: {                               // DSE
                br.get(4);
                int align = br.get1();
                int cnt = (int)br.get(8);
                if (cnt == 255) cnt += (int)br.get(8);
                if (align) br.align();
                br.skip(cnt * 8);
                break;
            }
            case 5: ok = skipPce(br); break;        // PCE
            case 6: {                               // FIL
                int cnt = (int)br.get(4);
                if (cnt == 15) cnt += (int)br.get(8) - 1;
                const size_t p0 = br.pos();
                if (cnt > 0) {
                    int type = (int)br.peek(4);
                    if (type == 13 || type == 14) {         // EXT_SBR_DATA(_CRC)
                        sbrSeen_ = true;
                        lastSbrFilBit = p0 - 4 - (cnt >= 15 ? 8 : 0) - 3;
                        if (sbr && elem > 0 && elem <= (int)sbrUnit_.size()) {
                            br.skip(4);
                            sbrUnit_[elem - 1]->parse(br, cnt * 8 - 4, type == 14);
                        }
                    }
                }
                br.setPos(p0 + (size_t)cnt * 8);
                break;
            }
            default: ok = false; break;             // CCE: não suportado
        }
        if (br.overrun()) ok = false;
    }
    if (!out) return ok && next == nch;
    if (sbr) {
        // canais que faltaram: só a sobreposição; depois o SBR em todos os elementos
        for (int c = next; c < nch; c++) {
            memcpy(dst + c * 1024, ch_[c].overlap, sizeof(float) * 1024);
            memset(ch_[c].overlap, 0, sizeof(ch_[c].overlap));
        }
        const int stride = outChannels_;
        int first = 0;
        for (size_t e = 0; e < layout_.size(); e++) {
            const int n = layout_[e] == 1 ? 2 : 1;
            const float* in[2] = {dst + first * 1024, dst + (first + n - 1) * 1024};
            float* o[2] = {out + outMap_[first], out + outMap_[first + n - 1]};
            int oc = n;
            if (psOut_) { o[1] = out + 1; oc = 2; }
            sbrUnit_[e]->apply(in, o, oc, stride);
            first += n;
        }
        return ok && next == nch;
    }
    if (!ok || next < nch) {
        // bloco ruim: silêncio nos canais que faltaram, e a sobreposição continua
        for (int c = next; c < nch; c++) {
            Channel& ch = ch_[c];
            for (int i = 0; i < 1024; i++) out[i * nch + outMap_[c]] = ch.overlap[i];
            memset(ch.overlap, 0, sizeof(ch.overlap));
        }
        return false;
    }
    return true;
}

} // namespace pm
