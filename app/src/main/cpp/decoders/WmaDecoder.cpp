#include "WmaDecoder.h"
#include "wma_tables.inc"
#include "aac_tables.inc"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace pm {

static constexpr int kBlockMinBits = 7;
static constexpr int kMaxSuperframe = 32768;

static const uint32_t* const kCoefCodes[6] = {kCoef0Codes, kCoef1Codes, kCoef2Codes, kCoef3Codes, kCoef4Codes, kCoef5Codes};
static const uint8_t* const kCoefBits[6] = {kCoef0Bits, kCoef1Bits, kCoef2Bits, kCoef3Bits, kCoef4Bits, kCoef5Bits};
static const uint16_t* const kLevels[6] = {kLevels0, kLevels1, kLevels2, kLevels3, kLevels4, kLevels5};
static const int kCoefN[6] = {666, 555, 1336, 1072, 476, 435};
static const int kLevelsN[6] = {60, 40, 340, 180, 70, 40};

static int frameLenBits(int rate, int version) {
    if (rate <= 16000) return 9;
    if (rate <= 22050 || (rate <= 32000 && version == 1)) return 10;
    return 11;
}

bool WmaDecoder::open(Source* src, std::string* error) {
    src_ = src;
    if (!asf_.open(src, error)) return false;
    if (asf_.formatTag == 0x160) version_ = 1;
    else if (asf_.formatTag == 0x161) version_ = 2;
    else if (asf_.formatTag == 0x162) { *error = "WMA Pro ainda não é suportado"; return false; }
    else if (asf_.formatTag == 0x163) { *error = "WMA Lossless requer a rota de decodificação 0x0163"; return false; }
    else if (asf_.formatTag == 0x0A) { *error = "WMA Voice não é suportado"; return false; }
    else { *error = "ASF sem áudio WMA"; return false; }
    nch_ = asf_.channels;
    rate_ = asf_.sampleRate;
    bitrate_ = asf_.avgBytesPerSec * 8;
    blockAlign_ = asf_.blockAlign;
    if (nch_ < 1 || nch_ > 2 || rate_ <= 0 || rate_ > 50000 || bitrate_ <= 0 || blockAlign_ <= 0) {
        *error = "WMA: parâmetros do fluxo inválidos";
        return false;
    }
    if (!initCodec(error)) return false;
    info_.sampleRate = rate_;
    info_.channels = nch_;
    info_.bitsPerSample = 0;
    info_.bitrateKbps = bitrate_ / 1000;
    info_.codec = version_ == 1 ? "WMA v1" : "WMA v2";
    skipStart_ = 2 * (int64_t)frameLen_;  // atraso do codificador + 1 quadro de sobreposição
    int64_t durMs = asf_.playDuration100ns / 10000 - asf_.prerollMs;
    total_ = durMs > 0 ? durMs * rate_ / 1000 : -1;
    info_.totalFrames = total_;
    resetState();
    discardUntil_ = skipStart_;
    return true;
}

bool WmaDecoder::initCodec(std::string* error) {
    const uint8_t* ex = asf_.extradata.data();
    int exLen = (int)asf_.extradata.size();
    int flags2 = 0;
    if (version_ == 1 && exLen >= 4) flags2 = ex[2] | ex[3] << 8;
    else if (version_ == 2 && exLen >= 6) flags2 = ex[4] | ex[5] << 8;
    useExpVlc_ = flags2 & 1;
    useBitReservoir_ = flags2 & 2;
    useVariableBlockLen_ = flags2 & 4;
    if (version_ == 2 && exLen >= 8 && (ex[4] | ex[5] << 8) == 0xd && useVariableBlockLen_) useVariableBlockLen_ = false;

    frameLenBits_ = frameLenBits(rate_, version_);
    frameLen_ = 1 << frameLenBits_;
    if (useVariableBlockLen_) {
        int nb = ((flags2 >> 3) & 3) + 1;
        if (bitrate_ / nch_ >= 32000) nb += 2;
        int nbMax = frameLenBits_ - kBlockMinBits;
        if (nb > nbMax) nb = nbMax;
        nbBlockSizes_ = nb + 1;
    } else {
        nbBlockSizes_ = 1;
    }
    useNoiseCoding_ = true;
    float highFreq = rate_ * 0.5f;
    int rate1 = rate_;
    if (version_ == 2) {
        if (rate1 >= 44100) rate1 = 44100;
        else if (rate1 >= 22050) rate1 = 22050;
        else if (rate1 >= 16000) rate1 = 16000;
        else if (rate1 >= 11025) rate1 = 11025;
        else if (rate1 >= 8000) rate1 = 8000;
    }
    float bps = (float)bitrate_ / (float)(nch_ * rate_);
    byteOffsetBits_ = (int)std::log2((double)(int)(bps * frameLen_ / 8.0 + 0.5)) + 2;
    { int v = (int)(bps * frameLen_ / 8.0 + 0.5); int l = 0; while (v > 1) { v >>= 1; l++; } byteOffsetBits_ = l + 2; }
    if (byteOffsetBits_ + 3 > 25) { *error = "WMA: taxa de bits inválida"; return false; }
    float bps1 = nch_ == 2 ? bps * 1.6f : bps;
    if (rate1 == 44100) {
        if (bps1 >= 0.61f) useNoiseCoding_ = false;
        else highFreq = highFreq * 0.4f;
    } else if (rate1 == 22050) {
        if (bps1 >= 1.16f) useNoiseCoding_ = false;
        else if (bps1 >= 0.72f) highFreq = highFreq * 0.7f;
        else highFreq = highFreq * 0.6f;
    } else if (rate1 == 16000) {
        if (bps > 0.5f) highFreq = highFreq * 0.5f;
        else highFreq = highFreq * 0.3f;
    } else if (rate1 == 11025) {
        highFreq = highFreq * 0.7f;
    } else if (rate1 == 8000) {
        if (bps <= 0.625f) highFreq = highFreq * 0.5f;
        else if (bps > 0.75f) useNoiseCoding_ = false;
        else highFreq = highFreq * 0.65f;
    } else {
        if (bps >= 0.8f) highFreq = highFreq * 0.75f;
        else if (bps >= 0.6f) highFreq = highFreq * 0.6f;
        else highFreq = highFreq * 0.5f;
    }

    coefsStart_ = version_ == 1 ? 3 : 0;
    memset(exponentBands_, 0, sizeof(exponentBands_));
    memset(exponentSizes_, 0, sizeof(exponentSizes_));
    for (int k = 0; k < nbBlockSizes_; k++) {
        int blockLen = frameLen_ >> k;
        if (version_ == 1) {
            // (como na referência, a v1 só preenche a linha 0)
            int lpos = 0, i;
            for (i = 0; i < 25; i++) {
                int a = kCriticalFreqs[i], b = rate_;
                int pos = ((blockLen * 2 * a) + (b >> 1)) / b;
                if (pos > blockLen) pos = blockLen;
                exponentBands_[0][i] = (uint16_t)(pos - lpos);
                if (pos >= blockLen) { i++; break; }
                lpos = pos;
            }
            exponentSizes_[0] = i;
        } else {
            const uint8_t* table = nullptr;
            int a = frameLenBits_ - kBlockMinBits - k;
            if (a < 3) {
                if (rate_ >= 44100) table = &kExpBand44100[a * 25];
                else if (rate_ >= 32000) table = &kExpBand32000[a * 25];
                else if (rate_ >= 22050) table = &kExpBand22050[a * 25];
            }
            if (table) {
                int n = *table++;
                for (int i = 0; i < n; i++) exponentBands_[k][i] = table[i];
                exponentSizes_[k] = n;
            } else {
                int j = 0, lpos = 0;
                for (int i = 0; i < 25; i++) {
                    int a2 = kCriticalFreqs[i], b = rate_;
                    int pos = ((blockLen * 2 * a2) + (b << 1)) / (4 * b);
                    pos <<= 2;
                    if (pos > blockLen) pos = blockLen;
                    if (pos > lpos) exponentBands_[k][j++] = (uint16_t)(pos - lpos);
                    if (pos >= blockLen) break;
                    lpos = pos;
                }
                exponentSizes_[k] = j;
            }
        }
        coefsEnd_[k] = (frameLen_ - ((frameLen_ * 9) / 100)) >> k;
        highBandStart_[k] = (int)((blockLen * 2 * highFreq) / rate_ + 0.5f);
        int n = exponentSizes_[k], j = 0, pos = 0;
        for (int i = 0; i < n; i++) {
            int start = pos;
            pos += exponentBands_[k][i];
            int end = pos;
            if (start < highBandStart_[k]) start = highBandStart_[k];
            if (end > coefsEnd_[k]) end = coefsEnd_[k];
            if (end > start && j < kHighBandMax) exponentHighBands_[k][j++] = end - start;
        }
        exponentHighSizes_[k] = j;
    }
    for (int i = 0; i < nbBlockSizes_; i++) {
        int n = 1 << (frameLenBits_ - i);
        windows_[i].resize(n);
        for (int j = 0; j < n; j++) windows_[i][j] = (float)std::sin((j + 0.5) * (M_PI / (2.0 * n)));
        mdct_[i].init(2 * n, -1.0 / 32768.0);
    }
    if (useNoiseCoding_) {
        noiseMult_ = useExpVlc_ ? 0.02f : 0.04f;
        uint32_t seed = 1;
        float norm = (float)((1.0 / (float)(1LL << 31)) * std::sqrt(3.0) * noiseMult_);
        for (int i = 0; i < kNoiseSize; i++) {
            seed = seed * 314159u + 1u;
            noiseTable_[i] = (float)((int32_t)seed) * norm;
        }
        std::vector<Huffman::Code> hc;
        for (int i = 0; i < 37; i++) hc.push_back({(uint32_t)kHgainCodes[3 * i], kHgainCodes[3 * i + 1], kHgainCodes[3 * i + 2]});
        hgainVlc_.build(hc);
    }
    if (useExpVlc_) {
        std::vector<Huffman::Code> ec;
        for (int i = 0; i < 121; i++) ec.push_back({kAacHcb0[i][0], (int)kAacHcb0[i][1], i});
        expVlc_.build(ec);
    } else {
        float wdel = (float)(M_PI / frameLen_);
        for (int i = 0; i < frameLen_; i++) lspCos_[i] = 2.0f * std::cos(wdel * i);
        for (int i = 0; i < 256; i++) lspPowE_[i] = std::exp2f((i - 126) * -0.25f);
        float b = 1.0f;
        for (int i = 127; i >= 0; i--) {
            int m = 128 + i;
            float a = (float)m * (0.5f / 128);
            a = (float)(1 / std::sqrt(std::sqrt(a)));
            lspPowM1_[i] = 2 * a - b;
            lspPowM2_[i] = b - a;
            b = a;
        }
    }
    int coefTable = 2;
    float bps1b = bps1;
    if (rate_ >= 32000) {
        if (bps1b < 0.72f) coefTable = 0;
        else if (bps1b < 1.16f) coefTable = 1;
    }
    for (int t = 0; t < 2; t++) {
        int idx = coefTable * 2 + t;
        int n = kCoefN[idx];
        std::vector<Huffman::Code> cc;
        for (int i = 0; i < n; i++) cc.push_back({kCoefCodes[idx][i], (int)kCoefBits[idx][i], i});
        coefVlc_[t].build(cc);
        runTable_[t].assign(n, 0);
        levelTable_[t].assign(n, 0.f);
        int i = 2, level = 1, k = 0;
        while (i < n && k < kLevelsN[idx]) {
            int l = kLevels[idx][k++];
            for (int j = 0; j < l && i < n; j++) { runTable_[t][i] = (uint16_t)j; levelTable_[t][i] = (float)level; i++; }
            level++;
        }
    }
    lastSuperframe_.assign(kMaxSuperframe + 64, 0);
    return true;
}

void WmaDecoder::resetState() {
    resetBlockLengths_ = 1;
    blockLenBits_ = nextBlockLenBits_ = prevBlockLenBits_ = frameLenBits_;
    memset(frameOut_, 0, sizeof(frameOut_));
    memset(exponentsInit_, 0, sizeof(exponentsInit_));
    maxExponent_[0] = maxExponent_[1] = 1.0f;
    lastSuperframeLen_ = 0;
    lastBitoffset_ = 0;
    pend_.clear();
    pendPos_ = 0;
    eof_ = false;
}

float WmaDecoder::powM14(float x) const {
    uint32_t u, tv;
    memcpy(&u, &x, 4);
    uint32_t e = u >> 23;
    uint32_t m = (u >> (23 - 7)) & 127;
    tv = ((u << 7) & ((1u << 23) - 1)) | (127u << 23);
    float t;
    memcpy(&t, &tv, 4);
    return lspPowE_[e & 255] * (lspPowM1_[m] + lspPowM2_[m] * t);
}

void WmaDecoder::decodeExpLsp(int ch) {
    float lsp[10];
    for (int i = 0; i < 10; i++) {
        int val = (i == 0 || i >= 8) ? (int)gb_.get(3) : (int)gb_.get(4);
        lsp[i] = kLspCodebook[i * 16 + val];
    }
    float valMax = 0;
    float* out = exponents_[ch];
    for (int i = 0; i < blockLen_; i++) {
        float p = 0.5f, q = 0.5f, w = lspCos_[i];
        for (int j = 1; j < 10; j += 2) {
            q *= w - lsp[j - 1];
            p *= w - lsp[j];
        }
        p *= p * (2.0f - w);
        q *= q * (2.0f + w);
        float v = powM14(p + q);
        if (v > valMax) valMax = v;
        out[i] = v;
    }
    maxExponent_[ch] = valMax;
}

bool WmaDecoder::decodeExpVlc(int ch) {
    const uint16_t* ptr = exponentBands_[frameLenBits_ - blockLenBits_];
    float* q = exponents_[ch];
    float* qEnd = q + blockLen_;
    float* const qLimit = exponents_[ch] + kBlockMaxSize;
    float maxScale = 0;
    int lastExp;
    auto pw = [](int e) { return (float)std::pow(10.0, e / 16.0); };
    auto fill = [&](float v, int n) {
        // replica o laço desenrolado da referência (escreve ao menos 1 grupo)
        int c = n & 3;
        if (c == 0) c = 4;
        for (;;) {
            for (int i = 0; i < c && q < qLimit; i++) *q++ = v;
            n -= 4;
            if (n <= 0) break;
            c = 4;
        }
    };
    if (version_ == 1) {
        lastExp = (int)gb_.get(5) + 10;
        float v = pw(lastExp);
        maxScale = v;
        fill(v, *ptr++);
    } else {
        lastExp = 36;
    }
    while (q < qEnd) {
        int code = expVlc_.decode(gb_);
        if (code < 0) return false;
        lastExp += code - 60;
        if ((unsigned)(lastExp + 60) >= 168u) return false;
        float v = pw(lastExp);
        if (v > maxScale) maxScale = v;
        fill(v, *ptr++);
    }
    maxExponent_[ch] = maxScale;
    return true;
}

bool WmaDecoder::runLevelDecode(int t, float* ptr, int numCoefs, int blockLen, int coefNbBits) {
    const unsigned mask = blockLen - 1;
    int offset = 0;
    for (; offset < numCoefs; offset++) {
        if (gb_.bitsLeft() == 0) return false;
        int code = coefVlc_[t].decode(gb_);
        if (code < 0) return false;
        if (code > 1) {
            offset += runTable_[t][code];
            int sign = gb_.get1();
            float lv = levelTable_[t][code];
            ptr[offset & mask] = sign ? lv : -lv;
        } else if (code == 1) {
            break;
        } else {
            // escape: a referência chama a rotina com version=0 (nível e salto de tamanho fixo)
            int level = (int)gb_.get(coefNbBits);
            offset += (int)gb_.get(frameLenBits_);
            int sign = gb_.get1();
            ptr[offset & mask] = sign ? (float)level : -(float)level;
        }
    }
    return offset <= numCoefs;
}

void WmaDecoder::window(float* out) {
    float* in = output_;
    if (blockLenBits_ <= prevBlockLenBits_) {
        int bl = blockLen_;
        const float* w = windows_[frameLenBits_ - blockLenBits_].data();
        for (int i = 0; i < bl; i++) out[i] += in[i] * w[i];
    } else {
        int bl = 1 << prevBlockLenBits_;
        int n = (blockLen_ - bl) / 2;
        const float* w = windows_[frameLenBits_ - prevBlockLenBits_].data();
        for (int i = 0; i < bl; i++) out[n + i] += in[n + i] * w[i];
        memcpy(out + n + bl, in + n + bl, n * sizeof(float));
    }
    out += blockLen_;
    in += blockLen_;
    if (blockLenBits_ <= nextBlockLenBits_) {
        int bl = blockLen_;
        const float* w = windows_[frameLenBits_ - blockLenBits_].data();
        for (int i = 0; i < bl; i++) out[i] = in[i] * w[bl - 1 - i];
    } else {
        int bl = 1 << nextBlockLenBits_;
        int n = (blockLen_ - bl) / 2;
        const float* w = windows_[frameLenBits_ - nextBlockLenBits_].data();
        memcpy(out, in, n * sizeof(float));
        for (int i = 0; i < bl; i++) out[n + i] = in[n + i] * w[bl - 1 - i];
        memset(out + n + bl, 0, n * sizeof(float));
    }
}

int WmaDecoder::decodeBlock() {
    if (useVariableBlockLen_) {
        int n = 0;
        { int v = nbBlockSizes_ - 1; while (v > 1) { v >>= 1; n++; } n += 1; if (nbBlockSizes_ - 1 == 0) n = 1; }
        if (resetBlockLengths_) {
            resetBlockLengths_ = 0;
            int v = (int)gb_.get(n);
            if (v >= nbBlockSizes_) return -1;
            prevBlockLenBits_ = frameLenBits_ - v;
            v = (int)gb_.get(n);
            if (v >= nbBlockSizes_) return -1;
            blockLenBits_ = frameLenBits_ - v;
        } else {
            prevBlockLenBits_ = blockLenBits_;
            blockLenBits_ = nextBlockLenBits_;
        }
        int v = (int)gb_.get(n);
        if (v >= nbBlockSizes_) return -1;
        nextBlockLenBits_ = frameLenBits_ - v;
    } else {
        nextBlockLenBits_ = prevBlockLenBits_ = blockLenBits_ = frameLenBits_;
    }
    if (frameLenBits_ - blockLenBits_ >= nbBlockSizes_) return -1;
    blockLen_ = 1 << blockLenBits_;
    if (blockPos_ + blockLen_ > frameLen_) return -1;
    if (nch_ == 2) msStereo_ = gb_.get1();
    int any = 0;
    for (int ch = 0; ch < nch_; ch++) { channelCoded_[ch] = gb_.get1(); any |= channelCoded_[ch]; }
    const int bsize = frameLenBits_ - blockLenBits_;
    if (any) {
        int totalGain = 1;
        for (;;) {
            if (gb_.bitsLeft() < 7) return -1;
            int a = (int)gb_.get(7);
            totalGain += a;
            if (a != 127) break;
        }
        int coefNbBits = totalGain < 15 ? 13 : totalGain < 32 ? 12 : totalGain < 40 ? 11 : totalGain < 45 ? 10 : 9;
        int nbCoefs[kMaxCh];
        int n = coefsEnd_[bsize] - coefsStart_;
        for (int ch = 0; ch < nch_; ch++) nbCoefs[ch] = n;
        if (useNoiseCoding_) {
            for (int ch = 0; ch < nch_; ch++) {
                if (!channelCoded_[ch]) continue;
                for (int i = 0; i < exponentHighSizes_[bsize]; i++) {
                    int a = gb_.get1();
                    highBandCoded_[ch][i] = a;
                    if (a) nbCoefs[ch] -= exponentHighBands_[bsize][i];
                }
            }
            for (int ch = 0; ch < nch_; ch++) {
                if (!channelCoded_[ch]) continue;
                int val = INT32_MIN;
                for (int i = 0; i < exponentHighSizes_[bsize]; i++) {
                    if (!highBandCoded_[ch][i]) continue;
                    if (val == INT32_MIN) val = (int)gb_.get(7) - 19;
                    else {
                        int d = hgainVlc_.decode(gb_);
                        if (d == -1 && gb_.bitsLeft() == 0) return -1;
                        val += d;
                    }
                    highBandValues_[ch][i] = val;
                }
            }
        }
        if (blockLenBits_ == frameLenBits_ || gb_.get1()) {
            for (int ch = 0; ch < nch_; ch++) {
                if (!channelCoded_[ch]) continue;
                if (useExpVlc_) { if (!decodeExpVlc(ch)) return -1; }
                else decodeExpLsp(ch);
                exponentsBsize_[ch] = bsize;
                exponentsInit_[ch] = 1;
            }
        }
        for (int ch = 0; ch < nch_; ch++)
            if (channelCoded_[ch] && !exponentsInit_[ch]) return -1;
        for (int ch = 0; ch < nch_; ch++) {
            if (channelCoded_[ch]) {
                int t = (ch == 1 && msStereo_);
                memset(coefs1_[ch], 0, blockLen_ * sizeof(float));
                if (!runLevelDecode(t, coefs1_[ch], nbCoefs[ch], blockLen_, coefNbBits)) return -1;
            }
            if (version_ == 1 && nch_ >= 2) gb_.align();
        }
        float mdctNorm;
        {
            int n4 = blockLen_ / 2;
            mdctNorm = 1.0f / (float)n4;
            if (version_ == 1) mdctNorm *= std::sqrt((float)n4);
        }
        for (int ch = 0; ch < nch_; ch++) {
            if (!channelCoded_[ch]) continue;
            float* c1 = coefs1_[ch];
            float* exps = exponents_[ch];
            const int esize = exponentsBsize_[ch];
            float mult = (float)(std::pow(10.0, totalGain * 0.05) / maxExponent_[ch]);
            mult *= mdctNorm;
            float* co = coefs_[ch];
            auto E = [&](const float* base, int i) { return base[(i << bsize) >> esize]; };
            if (useNoiseCoding_) {
                float mult1 = mult;
                for (int i = 0; i < coefsStart_; i++) {
                    *co++ = noiseTable_[noiseIndex_] * E(exps, i) * mult1;
                    noiseIndex_ = (noiseIndex_ + 1) & (kNoiseSize - 1);
                }
                int n1 = exponentHighSizes_[bsize];
                float expPower[kHighBandMax];
                const float* ex = exponents_[ch] + ((highBandStart_[bsize] << bsize) >> esize);
                int lastHigh = 0;
                for (int j = 0; j < n1; j++) {
                    int nn = exponentHighBands_[bsize][j];
                    if (highBandCoded_[ch][j]) {
                        float e2 = 0;
                        for (int i = 0; i < nn; i++) { float v = E(ex, i); e2 += v * v; }
                        expPower[j] = e2 / nn;
                        lastHigh = j;
                    }
                    ex += (nn << bsize) >> esize;
                }
                ex = exponents_[ch] + ((coefsStart_ << bsize) >> esize);
                for (int j = -1; j < n1; j++) {
                    int nn = j < 0 ? highBandStart_[bsize] - coefsStart_ : exponentHighBands_[bsize][j];
                    if (j >= 0 && highBandCoded_[ch][j]) {
                        mult1 = std::sqrt(expPower[j] / expPower[lastHigh]);
                        mult1 = mult1 * (float)std::pow(10.0, highBandValues_[ch][j] * 0.05);
                        mult1 = mult1 / (maxExponent_[ch] * noiseMult_);
                        mult1 *= mdctNorm;
                        for (int i = 0; i < nn; i++) {
                            float noise = noiseTable_[noiseIndex_];
                            noiseIndex_ = (noiseIndex_ + 1) & (kNoiseSize - 1);
                            *co++ = noise * E(ex, i) * mult1;
                        }
                    } else {
                        for (int i = 0; i < nn; i++) {
                            float noise = noiseTable_[noiseIndex_];
                            noiseIndex_ = (noiseIndex_ + 1) & (kNoiseSize - 1);
                            *co++ = ((*c1++) + noise) * E(ex, i) * mult;
                        }
                    }
                    ex += (nn << bsize) >> esize;
                }
                int nn = blockLen_ - coefsEnd_[bsize];
                mult1 = mult * ex[(-(1 << bsize)) >> esize];
                for (int i = 0; i < nn; i++) {
                    *co++ = noiseTable_[noiseIndex_] * mult1;
                    noiseIndex_ = (noiseIndex_ + 1) & (kNoiseSize - 1);
                }
            } else {
                for (int i = 0; i < coefsStart_; i++) *co++ = 0.0f;
                for (int i = 0; i < nbCoefs[ch]; i++) *co++ = c1[i] * E(exps, i) * mult;
                int nn = blockLen_ - coefsEnd_[bsize];
                for (int i = 0; i < nn; i++) *co++ = 0.0f;
            }
        }
        if (msStereo_ && channelCoded_[1]) {
            if (!channelCoded_[0]) {
                memset(coefs_[0], 0, sizeof(float) * blockLen_);
                channelCoded_[0] = 1;
            }
            for (int i = 0; i < blockLen_; i++) {
                float a = coefs_[0][i], b = coefs_[1][i];
                coefs_[0][i] = a + b;
                coefs_[1][i] = a - b;
            }
        }
    }
    for (int ch = 0; ch < nch_; ch++) {
        int n4 = blockLen_ / 2;
        if (channelCoded_[ch]) mdct_[bsize].full(coefs_[ch], output_);
        else if (!(msStereo_ && ch == 1)) memset(output_, 0, sizeof(output_));
        int index = frameLen_ / 2 + blockPos_ - n4;
        window(&frameOut_[ch][index]);
    }
    blockPos_ += blockLen_;
    return blockPos_ >= frameLen_ ? 1 : 0;
}

bool WmaDecoder::decodeFrame() {
    blockPos_ = 0;
    for (;;) {
        int r = decodeBlock();
        if (r < 0) return false;
        if (r) break;
    }
    size_t base = pend_.size();
    pend_.resize(base + (size_t)frameLen_ * nch_);
    float* o = pend_.data() + base;
    for (int ch = 0; ch < nch_; ch++) {
        for (int i = 0; i < frameLen_; i++) o[(size_t)i * nch_ + ch] = frameOut_[ch][i];
        memmove(&frameOut_[ch][0], &frameOut_[ch][frameLen_], frameLen_ * sizeof(float));
    }
    return true;
}

bool WmaDecoder::decodeSuperframe(const uint8_t* buf, int size) {
    if (size < blockAlign_) return false;
    size = blockAlign_;
    gb_.reset(buf, size);
    if (!useBitReservoir_) {
        if (!decodeFrame()) { lastSuperframeLen_ = 0; return false; }
        return true;
    }
    gb_.get(4);
    int nbFrames = (int)gb_.get(4) - (lastSuperframeLen_ <= 0);
    if (nbFrames <= 0) {
        if (nbFrames < 0 || gb_.bitsLeft() <= 8) return false;
        if (lastSuperframeLen_ + size - 1 > kMaxSuperframe) { lastSuperframeLen_ = 0; return false; }
        uint8_t* q = &lastSuperframe_[lastSuperframeLen_];
        for (int i = 0; i < size - 1; i++) *q++ = (uint8_t)gb_.get(8);
        lastSuperframeLen_ += size - 1;
        return true;
    }
    int bitOffset = (int)gb_.get(byteOffsetBits_ + 3);
    if (bitOffset > (int)gb_.bitsLeft()) { lastSuperframeLen_ = 0; return false; }
    if (lastSuperframeLen_ > 0) {
        if (lastSuperframeLen_ + ((bitOffset + 7) >> 3) > kMaxSuperframe) { lastSuperframeLen_ = 0; return false; }
        uint8_t* q = &lastSuperframe_[lastSuperframeLen_];
        int len = bitOffset;
        while (len > 7) { *q++ = (uint8_t)gb_.get(8); len -= 8; }
        if (len > 0) *q++ = (uint8_t)(gb_.get(len) << (8 - len));
        memset(q, 0, 8);
        BitBuf saved = gb_;
        gb_.reset(lastSuperframe_.data(), (size_t)lastSuperframeLen_ + ((bitOffset + 7) >> 3));
        if (lastBitoffset_ > 0) gb_.skip(lastBitoffset_);
        if (!decodeFrame()) { lastSuperframeLen_ = 0; return false; }
        nbFrames--;
        gb_ = saved;
    }
    int pos = bitOffset + 4 + 4 + byteOffsetBits_ + 3;
    if (pos >= kMaxSuperframe * 8 || pos > size * 8) { lastSuperframeLen_ = 0; return false; }
    gb_.reset(buf + (pos >> 3), size - (pos >> 3));
    if (pos & 7) gb_.skip(pos & 7);
    resetBlockLengths_ = 1;
    for (int i = 0; i < nbFrames; i++)
        if (!decodeFrame()) { lastSuperframeLen_ = 0; return false; }
    pos = (int)gb_.pos() + ((bitOffset + 4 + 4 + byteOffsetBits_ + 3) & ~7);
    lastBitoffset_ = pos & 7;
    pos >>= 3;
    int len = size - pos;
    if (len > kMaxSuperframe || len < 0) { lastSuperframeLen_ = 0; return false; }
    lastSuperframeLen_ = len;
    memcpy(lastSuperframe_.data(), buf + pos, len);
    return true;
}

bool WmaDecoder::pump() {
    if (eof_) return false;
    AsfDemuxer::Object o;
    if (!asf_.next(o)) {
        eof_ = true;
        // fim: a metade final da última sobreposição
        size_t base = pend_.size();
        pend_.resize(base + (size_t)frameLen_ * nch_);
        float* out = pend_.data() + base;
        for (int ch = 0; ch < nch_; ch++)
            for (int i = 0; i < frameLen_; i++) out[(size_t)i * nch_ + ch] = frameOut_[ch][i];
        return true;
    }
    for (size_t off = 0; off + blockAlign_ <= o.data.size(); off += blockAlign_)
        decodeSuperframe(o.data.data() + off, blockAlign_);
    return true;
}

int WmaDecoder::read(float* out, int maxFrames) {
    int done = 0;
    while (done < maxFrames) {
        size_t avail = pend_.size() / nch_ - pendPos_;
        if (avail > 0) {
            int64_t abs = pos_ + (int64_t)pendPos_;
            if (abs < discardUntil_) {
                pendPos_ += (size_t)std::min<int64_t>((int64_t)avail, discardUntil_ - abs);
                continue;
            }
            int64_t outPos = abs - skipStart_;
            if (total_ >= 0 && outPos >= total_) { pendPos_ = pend_.size() / nch_; eof_ = true; break; }
            size_t n = std::min<size_t>(avail, (size_t)(maxFrames - done));
            if (total_ >= 0) n = (size_t)std::min<int64_t>((int64_t)n, total_ - outPos);
            memcpy(out + (size_t)done * nch_, pend_.data() + pendPos_ * nch_, sizeof(float) * n * nch_);
            pendPos_ += n;
            done += (int)n;
            continue;
        }
        pos_ += (int64_t)pendPos_;
        pend_.clear();
        pendPos_ = 0;
        if (!pump()) break;
    }
    return done;
}

bool WmaDecoder::seek(int64_t frame) {
    if (frame < 0) frame = 0;
    int64_t target = frame + skipStart_;           // em amostras decodificadas
    resetState();
    // volta um pouco para recompor a sobreposição e o reservatório de bits
    int64_t wantMs = (target - 2 * frameLen_) * 1000 / rate_;
    if (wantMs <= 0) {
        asf_.rewind();
        pos_ = 0;
    } else {
        int64_t t = asf_.seekTime(wantMs);
        // objetos começam em fronteiras de quadro: arredonda para o quadro mais próximo
        int64_t f = (t * rate_ / 1000 + frameLen_ / 2) / frameLen_;
        pos_ = f * frameLen_;
    }
    discardUntil_ = target;
    return true;
}

} // namespace pm
