// PlayerMusica — Monkey's Audio (APE), versões 3.93 a 3.99+ (o formato atual).
// Cada quadro é independente: decodificador de faixa (range coder) adaptativo,
// cascata de filtros NN e preditor adaptativo de ordem fixa, depois descorrelação
// estéreo. Algoritmos transcritos da descrição do formato no decodificador do
// FFmpeg (libavcodec/apedec.c, LGPL 2.1+).
#include "ApeDecoder.h"
#include <algorithm>
#include <cstring>

namespace pm {

namespace {

constexpr int kYDelayA = 18 + 8 * 4, kYDelayB = 18 + 8 * 3, kXDelayA = 18 + 8 * 2, kXDelayB = 18 + 8;
constexpr int kYAdaptA = 18, kXAdaptA = 14, kYAdaptB = 10, kXAdaptB = 5;
constexpr uint32_t kFlagMonoSilence = 1, kFlagStereoSilence = 3, kFlagPseudoStereo = 4;

const uint16_t kFilterOrders[5][3] = {{0, 0, 0}, {16, 0, 0}, {64, 0, 0}, {32, 256, 0}, {16, 256, 1280}};
const uint8_t kFilterFrac[5][3] = {{0, 0, 0}, {11, 0, 0}, {11, 0, 0}, {10, 13, 0}, {11, 13, 15}};

const uint16_t kCounts3970[22] = {0, 14824, 28224, 39348, 47855, 53994, 58171, 60926, 62682, 63786, 64463,
                                  64878, 65126, 65276, 65365, 65419, 65450, 65469, 65480, 65487, 65491, 65493};
const uint16_t kDiff3970[21] = {14824, 13400, 11124, 8507, 6139, 4177, 2755, 1756, 1104, 677, 415,
                                248, 150, 89, 54, 31, 19, 11, 7, 4, 2};
const uint16_t kCounts3980[22] = {0, 19578, 36160, 48417, 56323, 60899, 63265, 64435, 64971, 65232, 65351,
                                  65416, 65447, 65466, 65476, 65482, 65485, 65488, 65490, 65491, 65492, 65493};
const uint16_t kDiff3980[21] = {19578, 16582, 12257, 7906, 4576, 2366, 1170, 536, 261, 119, 65,
                                31, 19, 10, 6, 3, 3, 2, 1, 1, 1};
const int32_t kInitCoeffs3930[4] = {360, 317, -109, 98};

template <typename T> inline int apeSign(T x) { return (x < 0) - (x > 0); }   // sinal invertido

uint32_t crcTable[256];
bool crcInit = [] {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crcTable[i] = c;
    }
    return true;
}();

// produto escalar com os coeficientes antigos e adaptação dos coeficientes (laços separados
// para o compilador vetorizar; ordem é múltiplo de 16)
inline int32_t dotAndAdapt(int16_t* __restrict c, const int16_t* __restrict d, const int16_t* __restrict a,
                           int order, int16_t mul) {
    uint32_t acc[8] = {};
    for (int j = 0; j < order; j += 8)
        for (int k = 0; k < 8; k++) acc[k] += (uint32_t)((int32_t)c[j + k] * d[j + k]);
    uint32_t sum = 0;
    for (int k = 0; k < 8; k++) sum += acc[k];
    for (int j = 0; j < order; j++) c[j] = (int16_t)(c[j] + mul * a[j]);
    return (int32_t)sum;
}

inline int16_t clip16(int32_t v) { return (int16_t)std::min(32767, std::max(-32768, v)); }

} // namespace

// ---------------------------------------------------------------- cabeçalho

bool ApeDecoder::open(Source* src, std::string* error) {
    src_ = src;
    uint8_t b[10] = {};
    int64_t junk = 0;
    src->seek(0);
    src->read(b, 10);
    if (memcmp(b, "ID3", 3) == 0)
        junk = 10 + ((b[6] & 0x7f) << 21 | (b[7] & 0x7f) << 14 | (b[8] & 0x7f) << 7 | (b[9] & 0x7f)) + ((b[5] & 0x10) ? 10 : 0);
    src->seek(junk);
    uint8_t tag[4];
    if (!src->readFully(tag, 4) || memcmp(tag, "MAC ", 4) != 0) { *error = "APE: assinatura inválida"; return false; }
    bool ok = true;
    version_ = src->readLE16(&ok);
    if (version_ < 3930) {
        *error = "APE: versão " + std::to_string(version_ / 1000) + "." + std::to_string(version_ % 1000 / 10) +
                 " (anterior a 3.93) não suportada";
        return false;
    }
    uint32_t descLen = 0, headerLen = 0, seekLen = 0, wavHeaderLen = 0, wavTailLen = 0;
    uint16_t flags = 0;
    if (version_ >= 3980) {
        src->readLE16();
        descLen = src->readLE32();
        headerLen = src->readLE32();
        seekLen = src->readLE32();
        wavHeaderLen = src->readLE32();
        src->readLE32(); src->readLE32();          // tamanho dos dados de áudio
        wavTailLen = src->readLE32();
        src->skip(16);                             // MD5
        if (descLen > 52) src->skip(descLen - 52);
        level_ = src->readLE16();
        flags = src->readLE16();
        blocksPerFrame_ = src->readLE32();
        finalBlocks_ = src->readLE32();
        totalFrames_ = src->readLE32();
        bps_ = src->readLE16();
        nch_ = src->readLE16();
        rate_ = (int)src->readLE32(&ok);
    } else {
        headerLen = 32;
        level_ = src->readLE16();
        flags = src->readLE16();
        nch_ = src->readLE16();
        rate_ = (int)src->readLE32();
        wavHeaderLen = src->readLE32();
        wavTailLen = src->readLE32();
        totalFrames_ = src->readLE32();
        finalBlocks_ = src->readLE32(&ok);
        if (flags & 4) { src->skip(4); headerLen += 4; }                    // nível de pico
        if (flags & 16) { seekLen = src->readLE32() * 4; headerLen += 4; }  // elementos de busca
        else seekLen = totalFrames_ * 4;
        bps_ = (flags & 1) ? 8 : (flags & 8) ? 24 : 16;
        blocksPerFrame_ = version_ >= 3950 ? 73728 * 4 : 73728;
        if (!(flags & 32)) src->skip(wavHeaderLen);
    }
    if (!ok || totalFrames_ == 0 || totalFrames_ > (1u << 24) || seekLen / 4 < totalFrames_) {
        *error = "APE: cabeçalho inválido";
        return false;
    }
    if (nch_ < 1 || nch_ > 2 || rate_ <= 0 || rate_ > 768000 || (bps_ != 8 && bps_ != 16 && bps_ != 24)) {
        *error = "APE: formato não suportado (" + std::to_string(nch_) + " canais, " + std::to_string(bps_) + " bits)";
        return false;
    }
    if (level_ % 1000 || level_ < 1000 || level_ > 5000) { *error = "APE: nível de compressão inválido"; return false; }
    if (blocksPerFrame_ == 0 || blocksPerFrame_ > (1u << 24) || finalBlocks_ > blocksPerFrame_ ||
        (finalBlocks_ == 0 && totalFrames_ > 0)) {
        *error = "APE: tamanho de quadro inválido";
        return false;
    }
    fset_ = level_ / 1000 - 1;

    // tabela de busca: posição de cada quadro
    int64_t firstFrame = junk + descLen + headerLen + seekLen + wavHeaderLen;
    const int64_t fsize = src->size();
    if ((version_ >= 3980 && (descLen < 52 || headerLen < 24)) ||
        (fsize > 0 && (firstFrame >= fsize || wavTailLen >= fsize - firstFrame))) {
        *error = "APE: dados de áudio ausentes ou truncados";
        return false;
    }
    framePos_.resize(totalFrames_);
    framePos_[0] = firstFrame;
    src->readLE32();
    for (uint32_t i = 1; i < totalFrames_; i++) {
        framePos_[i] = (int64_t)src->readLE32(&ok) + junk;
        if (!ok || framePos_[i] <= framePos_[i - 1] || (fsize > 0 && framePos_[i] >= fsize - wavTailLen)) { *error = "APE: tabela de busca inválida"; return false; }
    }
    dataEnd_ = fsize > 0 ? fsize - wavTailLen : framePos_.back() + (int64_t)finalBlocks_ * 8;
    if (dataEnd_ <= framePos_.back()) dataEnd_ = framePos_.back() + (int64_t)finalBlocks_ * 8;

    info_.sampleRate = rate_;
    info_.channels = nch_;
    info_.bitsPerSample = bps_;
    info_.totalFrames = (int64_t)(totalFrames_ - 1) * blocksPerFrame_ + finalBlocks_;
    info_.codec = "APE";
    if (info_.totalFrames > 0 && fsize > 0)
        info_.bitrateKbps = (int)((fsize - firstFrame) * 8 * (int64_t)rate_ / info_.totalFrames / 1000);
    for (int l = 0; l < kLevels; l++)
        for (int c = 0; c < 2; c++) filters_[l][c].reset(kFilterOrders[fset_][l], kFilterFrac[fset_][l]);
    lastInterim_ = 0;
    curFrame_ = -1;
    outBlocks_ = outPos_ = 0;
    discard_ = 0;
    return true;
}

// ---------------------------------------------------------------- decodificador de faixa

void ApeDecoder::rcStart() {
    rcBuffer_ = ptr_ < end_ ? data_[ptr_++] : (err_ = true, 0);
    rcLow_ = rcBuffer_ >> 1;
    rcRange_ = 1u << 7;
}

void ApeDecoder::rcNormalize() {
    if (!rcRange_) { err_ = true; rcRange_ = 1u << 24; return; }
    while (rcRange_ <= (1u << 23)) {
        rcBuffer_ <<= 8;
        if (ptr_ < end_) rcBuffer_ += data_[ptr_++];
        else err_ = true;
        rcLow_ = (rcLow_ << 8) | ((rcBuffer_ >> 1) & 0xFF);
        rcRange_ <<= 8;
    }
}

uint32_t ApeDecoder::rcCulFreq(uint32_t tot) {
    rcNormalize();
    rcHelp_ = rcRange_ / tot;
    return rcHelp_ ? rcLow_ / rcHelp_ : (err_ = true, 0);
}

uint32_t ApeDecoder::rcCulShift(int shift) {
    rcNormalize();
    rcHelp_ = rcRange_ >> shift;
    return rcHelp_ ? rcLow_ / rcHelp_ : (err_ = true, 0);
}

void ApeDecoder::rcUpdate(uint32_t syF, uint32_t ltF) {
    rcLow_ -= rcHelp_ * ltF;
    rcRange_ = rcHelp_ * syF;
}

uint32_t ApeDecoder::rcBits(int n) {
    uint32_t s = rcCulShift(n);
    rcUpdate(1, s);
    return s;
}

int ApeDecoder::rcSymbol(const uint16_t* counts, const uint16_t* diff) {
    uint32_t cf = rcCulShift(16);
    if (cf > 65492) {
        rcUpdate(1, cf);
        if (cf > 65535) err_ = true;
        return (int)cf - 65535 + 63;
    }
    int s = 0;
    while (counts[s + 1] <= cf) s++;
    rcUpdate(diff[s], counts[s]);
    return s;
}

static inline void updateRice(uint32_t& k, uint32_t& ksum, uint32_t x) {
    uint32_t lim = k ? 1u << (k + 4) : 0;
    ksum += ((x + 1) / 2) - ((ksum + 16) >> 5);
    if (ksum < lim) k--;
    else if (ksum >= (1u << (k + 5)) && k < 24) k++;
}

static inline int32_t riceToSigned(uint32_t x) { return (int32_t)(((x >> 1) ^ ((x & 1) - 1)) + 1); }

int32_t ApeDecoder::value3900(Rice& r) {
    int overflow = rcSymbol(kCounts3970, kDiff3970);
    int tmpk;
    if (overflow == 63) {
        tmpk = (int)rcBits(5);
        overflow = 0;
    } else {
        tmpk = r.k < 1 ? 0 : (int)r.k - 1;
    }
    uint32_t x;
    if (tmpk <= 16 || version_ < 3910) {
        if (tmpk > 23) { err_ = true; return 0; }
        x = rcBits(tmpk);
    } else if (tmpk <= 31) {
        x = rcBits(16);
        x |= rcBits(tmpk - 16) << 16;
    } else {
        err_ = true;
        return 0;
    }
    x += (uint32_t)overflow << tmpk;
    updateRice(r.k, r.ksum, x);
    return riceToSigned(x);
}

int32_t ApeDecoder::value3990(Rice& r) {
    uint32_t pivot = std::max<uint32_t>(r.ksum >> 5, 1);
    uint32_t overflow = (uint32_t)rcSymbol(kCounts3980, kDiff3980);
    if (overflow == 63) {
        overflow = rcBits(16) << 16;
        overflow |= rcBits(16);
    }
    uint32_t base;
    if (pivot < 0x10000) {
        base = rcCulFreq(pivot);
        rcUpdate(1, base);
    } else {
        uint32_t hi = pivot;
        int bbits = 0;
        while (hi & ~0xFFFFu) { hi >>= 1; bbits++; }
        uint32_t bh = rcCulFreq(hi + 1);
        rcUpdate(1, bh);
        uint32_t bl = rcCulFreq(1u << bbits);
        rcUpdate(1, bl);
        base = (bh << bbits) + bl;
    }
    uint32_t x = base + overflow * pivot;
    updateRice(r.k, r.ksum, x);
    return riceToSigned(x);
}

// ---------------------------------------------------------------- filtros NN

void ApeDecoder::Filter::reset(int ord, int fb) {
    order = ord;
    fracbits = fb;
    if (!ord) { buf.clear(); return; }
    buf.assign((size_t)ord * 3 + kHistory, 0);
    delay = ord + ord * 2;     // historybuffer (= ord) + 2*ord
    adapt = ord + ord;         // historybuffer + ord
    avg = 0;
}

void ApeDecoder::applyFilter(Filter& f, int32_t* d, int n, int interim) {
    const int order = f.order, fb = f.fracbits;
    const int32_t round = 1 << (fb - 1);
    int16_t* b = f.buf.data();
    int16_t* coeffs = b;
    const int hist = order;
    for (int i = 0; i < n; i++) {
        const int16_t* dl = b + f.delay - order;
        const int16_t* ad = b + f.adapt - order;
        const int16_t mul = (int16_t)apeSign(d[i]);
        int32_t res = dotAndAdapt(coeffs, dl, ad, order, mul);
        if (interim) res = (int32_t)(((int64_t)res + round) >> fb);
        else res = (int32_t)((uint32_t)res + (uint32_t)round) >> fb;
        res = (int32_t)((uint32_t)res + (uint32_t)d[i]);
        d[i] = res;

        b[f.delay++] = clip16(res);
        if (version_ < 3980) {
            b[f.adapt] = res == 0 ? 0 : (int16_t)(((res >> 28) & 8) - 4);
            b[f.adapt - 4] >>= 1;
            b[f.adapt - 8] >>= 1;
        } else {
            uint32_t absres = res < 0 ? 0u - (uint32_t)res : (uint32_t)res;
            if (absres)
                b[f.adapt] = (int16_t)(apeSign(res) *
                    (8 << ((absres > f.avg * 3LL) + (absres > (f.avg + f.avg / 3)))));
            else
                b[f.adapt] = 0;
            f.avg += (uint32_t)((int32_t)(absres - f.avg) / 16);
            b[f.adapt - 1] >>= 1;
            b[f.adapt - 2] >>= 1;
            b[f.adapt - 8] >>= 1;
        }
        f.adapt++;
        if (f.delay == hist + kHistory + order * 2) {
            memmove(b + hist, b + f.delay - order * 2, sizeof(int16_t) * order * 2);
            f.delay = hist + order * 2;
            f.adapt = hist + order;
        }
    }
}

void ApeDecoder::applyFilters(int32_t* d, int ch, int n, int interim) {
    for (int l = 0; l < kLevels; l++) {
        if (!kFilterOrders[fset_][l]) break;
        applyFilter(filters_[l][ch], d, n, interim);
    }
}

// ---------------------------------------------------------------- preditores

void ApeDecoder::predictor3930(int32_t* d, int n, int filter, int delayA) {
    // (usado por quadro inteiro só no mono; no estéreo é chamado amostra a amostra)
    Pred32& p = p32_;
    for (int i = 0; i < n; i++) {
        int32_t* buf = p.hist + p.buf;
        buf[delayA] = p.lastA[filter];
        uint32_t d0 = (uint32_t)buf[delayA];
        uint32_t d1 = (uint32_t)buf[delayA] - (uint32_t)buf[delayA - 1];
        uint32_t d2 = (uint32_t)buf[delayA - 1] - (uint32_t)buf[delayA - 2];
        uint32_t d3 = (uint32_t)buf[delayA - 2] - (uint32_t)buf[delayA - 3];
        int32_t predA = (int32_t)(d0 * p.coeffsA[filter][0] + d1 * p.coeffsA[filter][1] +
                                  d2 * p.coeffsA[filter][2] + d3 * p.coeffsA[filter][3]);
        int32_t dec = d[i];
        p.lastA[filter] = (int32_t)((uint32_t)dec + (uint32_t)(predA >> 9));
        p.filterA[filter] = (int32_t)((uint32_t)p.lastA[filter] + (uint32_t)((int32_t)((uint32_t)p.filterA[filter] * 31u) >> 5));
        int sign = apeSign(dec);
        p.coeffsA[filter][0] += (uint32_t)((((int32_t)d0 < 0) * 2 - 1) * sign);
        p.coeffsA[filter][1] += (uint32_t)((((int32_t)d1 < 0) * 2 - 1) * sign);
        p.coeffsA[filter][2] += (uint32_t)((((int32_t)d2 < 0) * 2 - 1) * sign);
        p.coeffsA[filter][3] += (uint32_t)((((int32_t)d3 < 0) * 2 - 1) * sign);
        d[i] = p.filterA[filter];
    }
}

static inline int32_t updateFilter64(int64_t* buf, int64_t* lastA, int64_t* filterA, int64_t* filterB,
                                     uint64_t (*coeffsA)[4], uint64_t (*coeffsB)[5], int32_t decoded, int filter,
                                     int delayA, int delayB, int adaptA, int adaptB, int interim) {
    buf[delayA] = lastA[filter];
    buf[adaptA] = apeSign(buf[delayA]);
    buf[delayA - 1] = (int64_t)((uint64_t)buf[delayA] - (uint64_t)buf[delayA - 1]);
    buf[adaptA - 1] = apeSign(buf[delayA - 1]);
    const uint64_t* cA = coeffsA[filter];
    int64_t predA = (int64_t)((uint64_t)buf[delayA] * cA[0] + (uint64_t)buf[delayA - 1] * cA[1] +
                              (uint64_t)buf[delayA - 2] * cA[2] + (uint64_t)buf[delayA - 3] * cA[3]);

    buf[delayB] = (int64_t)((uint64_t)filterA[filter ^ 1] - (uint64_t)((int64_t)((uint64_t)filterB[filter] * 31ull) >> 5));
    buf[adaptB] = apeSign(buf[delayB]);
    buf[delayB - 1] = (int64_t)((uint64_t)buf[delayB] - (uint64_t)buf[delayB - 1]);
    buf[adaptB - 1] = apeSign(buf[delayB - 1]);
    filterB[filter] = filterA[filter ^ 1];
    const uint64_t* cB = coeffsB[filter];
    int64_t predB = (int64_t)((uint64_t)buf[delayB] * cB[0] + (uint64_t)buf[delayB - 1] * cB[1] +
                              (uint64_t)buf[delayB - 2] * cB[2] + (uint64_t)buf[delayB - 3] * cB[3] +
                              (uint64_t)buf[delayB - 4] * cB[4]);

    if (interim < 1) {
        int64_t a = (int32_t)predA, b = (int32_t)predB;
        lastA[filter] = (int32_t)((uint32_t)decoded + (uint32_t)((int32_t)(a + (b >> 1)) >> 10));
    } else {
        lastA[filter] = (int64_t)((uint64_t)(int64_t)decoded +
                                  (uint64_t)((int64_t)((uint64_t)predA + (uint64_t)(predB >> 1)) >> 10));
    }
    filterA[filter] = (int64_t)((uint64_t)lastA[filter] + (uint64_t)((int64_t)((uint64_t)filterA[filter] * 31ull) >> 5));

    int64_t sign = apeSign(decoded);
    coeffsA[filter][0] += (uint64_t)(buf[adaptA] * sign);
    coeffsA[filter][1] += (uint64_t)(buf[adaptA - 1] * sign);
    coeffsA[filter][2] += (uint64_t)(buf[adaptA - 2] * sign);
    coeffsA[filter][3] += (uint64_t)(buf[adaptA - 3] * sign);
    coeffsB[filter][0] += (uint64_t)(buf[adaptB] * sign);
    coeffsB[filter][1] += (uint64_t)(buf[adaptB - 1] * sign);
    coeffsB[filter][2] += (uint64_t)(buf[adaptB - 2] * sign);
    coeffsB[filter][3] += (uint64_t)(buf[adaptB - 3] * sign);
    coeffsB[filter][4] += (uint64_t)(buf[adaptB - 4] * sign);
    return (int32_t)filterA[filter];
}

void ApeDecoder::predictor3950Stereo(int n, int interim) {
    Pred64& p = p64_;
    int32_t* d0 = dec_[0].data();
    int32_t* d1 = dec_[1].data();
    for (int i = 0; i < n; i++) {
        int64_t* buf = p.hist + p.buf;
        d0[i] = updateFilter64(buf, p.lastA, p.filterA, p.filterB, p.coeffsA, p.coeffsB, d0[i], 0,
                               kYDelayA, kYDelayB, kYAdaptA, kYAdaptB, interim);
        d1[i] = updateFilter64(buf, p.lastA, p.filterA, p.filterB, p.coeffsA, p.coeffsB, d1[i], 1,
                               kXDelayA, kXDelayB, kXAdaptA, kXAdaptB, interim);
        if (++p.buf == kHistory) {
            memmove(p.hist, p.hist + kHistory, sizeof(int64_t) * kPredSize);
            p.buf = 0;
        }
    }
}

void ApeDecoder::predictor3950Mono(int n, int interim) {
    Pred64& p = p64_;
    int32_t* d = dec_[0].data();
    int32_t currentA = (int32_t)p.lastA[0];
    for (int i = 0; i < n; i++) {
        int64_t* buf = p.hist + p.buf;
        int32_t A = d[i];
        buf[kYDelayA] = currentA;
        buf[kYDelayA - 1] = (int64_t)((uint64_t)buf[kYDelayA] - (uint64_t)buf[kYDelayA - 1]);
        int64_t predA = (int64_t)((uint64_t)buf[kYDelayA] * p.coeffsA[0][0] + (uint64_t)buf[kYDelayA - 1] * p.coeffsA[0][1] +
                                  (uint64_t)buf[kYDelayA - 2] * p.coeffsA[0][2] + (uint64_t)buf[kYDelayA - 3] * p.coeffsA[0][3]);
        if (interim) currentA = (int32_t)((uint64_t)(int64_t)A + (uint64_t)(predA >> 10));
        else currentA = (int32_t)((uint64_t)(int64_t)A + (uint64_t)(int64_t)((int32_t)predA >> 10));
        buf[kYAdaptA] = apeSign(buf[kYDelayA]);
        buf[kYAdaptA - 1] = apeSign(buf[kYDelayA - 1]);
        int64_t sign = apeSign(A);
        p.coeffsA[0][0] += (uint64_t)(buf[kYAdaptA] * sign);
        p.coeffsA[0][1] += (uint64_t)(buf[kYAdaptA - 1] * sign);
        p.coeffsA[0][2] += (uint64_t)(buf[kYAdaptA - 2] * sign);
        p.coeffsA[0][3] += (uint64_t)(buf[kYAdaptA - 3] * sign);
        if (++p.buf == kHistory) {
            memmove(p.hist, p.hist + kHistory, sizeof(int64_t) * kPredSize);
            p.buf = 0;
        }
        p.filterA[0] = (int64_t)((uint64_t)(int64_t)currentA + (uint64_t)((int64_t)((uint64_t)p.filterA[0] * 31u) >> 5));
        d[i] = (int32_t)p.filterA[0];
    }
    p.lastA[0] = currentA;
}

// ---------------------------------------------------------------- quadro

bool ApeDecoder::unpack(int n, int interim) {
    err_ = false;
    ptr_ = bodyStart_;
    // início do decodificador de entropia
    auto be32 = [&]() -> uint32_t {
        if (ptr_ + 4 > end_) { err_ = true; return 0; }
        uint32_t v = (uint32_t)data_[ptr_] << 24 | (uint32_t)data_[ptr_ + 1] << 16 | (uint32_t)data_[ptr_ + 2] << 8 | data_[ptr_ + 3];
        ptr_ += 4;
        return v;
    };
    crc_ = be32();
    frameFlags_ = 0;
    if (crc_ & 0x80000000u) {
        crc_ &= ~0x80000000u;
        frameFlags_ = be32();
    }
    if (err_) return false;
    riceX_ = riceY_ = Rice{10, (1u << 10) * 16};
    ptr_++;              // os primeiros 8 bits são ignorados
    rcStart();

    // preditores
    p64_ = Pred64{};
    memset(p64_.hist, 0, sizeof(p64_.hist));
    p32_ = Pred32{};
    memset(p32_.hist, 0, sizeof(p32_.hist));
    for (int c = 0; c < 2; c++)
        for (int k = 0; k < 4; k++) {
            p64_.coeffsA[c][k] = (uint64_t)(int64_t)kInitCoeffs3930[k];
            p32_.coeffsA[c][k] = (uint32_t)kInitCoeffs3930[k];
        }
    for (int l = 0; l < kLevels; l++)
        for (int c = 0; c < 2; c++) filters_[l][c].reset(kFilterOrders[fset_][l], kFilterFrac[fset_][l]);

    std::fill(dec_[0].begin(), dec_[0].begin() + n, 0);
    std::fill(dec_[1].begin(), dec_[1].begin() + n, 0);
    int32_t* d0 = dec_[0].data();
    int32_t* d1 = dec_[1].data();

    if (nch_ == 1 || (frameFlags_ & kFlagPseudoStereo)) {
        if (frameFlags_ & kFlagStereoSilence) return true;     // silêncio
        if (version_ >= 3990) for (int i = 0; i < n && !err_; i++) d0[i] = value3990(riceY_);
        else for (int i = 0; i < n && !err_; i++) d0[i] = value3900(riceY_);
        if (err_) return false;
        if (version_ >= 3950) {
            applyFilters(d0, 0, n, interim != 0);
            predictor3950Mono(n, interim == 1);
        } else {
            applyFilters(d0, 0, n, 0);
            p32_.buf = 0;
            for (int i = 0; i < n; i++) {
                predictor3930(d0 + i, 1, 0, kYDelayA);
                if (++p32_.buf == kHistory) { memmove(p32_.hist, p32_.hist + kHistory, sizeof(int32_t) * kPredSize); p32_.buf = 0; }
            }
        }
        if (nch_ == 2) memcpy(d1, d0, sizeof(int32_t) * n);
        return true;
    }

    if ((frameFlags_ & kFlagStereoSilence) == kFlagStereoSilence) return true;
    if (version_ >= 3990) {
        for (int i = 0; i < n && !err_; i++) { d0[i] = value3990(riceY_); d1[i] = value3990(riceX_); }
    } else {
        for (int i = 0; i < n && !err_; i++) { d0[i] = value3900(riceY_); d1[i] = value3900(riceX_); }
    }
    if (err_) return false;
    if (version_ >= 3950) {
        applyFilters(d0, 0, n, interim != 0);
        applyFilters(d1, 1, n, interim != 0);
        predictor3950Stereo(n, interim == 1);
    } else {
        applyFilters(d0, 0, n, 0);
        applyFilters(d1, 1, n, 0);
        for (int i = 0; i < n; i++) {
            int32_t Y = d1[i], X = d0[i];
            d0[i] = Y; predictor3930(d0 + i, 1, 0, kYDelayA);
            d1[i] = X; predictor3930(d1 + i, 1, 1, kXDelayA);
            if (++p32_.buf == kHistory) { memmove(p32_.hist, p32_.hist + kHistory, sizeof(int32_t) * kPredSize); p32_.buf = 0; }
        }
    }
    // descorrelação
    for (int i = 0; i < n; i++) {
        uint32_t left = (uint32_t)d1[i] - (uint32_t)(d0[i] / 2);
        uint32_t right = left + (uint32_t)d0[i];
        d0[i] = (int32_t)left;
        d1[i] = (int32_t)right;
    }
    return true;
}

uint32_t ApeDecoder::frameCrc(int n) const {
    uint32_t crc = 0xFFFFFFFFu;
    const int bytes = bps_ / 8;
    for (int i = 0; i < n; i++)
        for (int c = 0; c < nch_; c++) {
            int32_t v = dec_[c][i];
            uint32_t u = bps_ == 8 ? (uint32_t)((v + 0x80) & 0xff) : (uint32_t)v;
            for (int k = 0; k < bytes; k++) crc = crcTable[(crc ^ (u >> (8 * k))) & 0xFF] ^ (crc >> 8);
        }
    return (~crc) >> 1;
}

bool ApeDecoder::decodeFrame(int idx) {
    const int n = idx == (int)totalFrames_ - 1 ? (int)finalBlocks_ : (int)blocksPerFrame_;
    outBlocks_ = n;
    outPos_ = 0;
    if ((int)dec_[0].size() < n) { dec_[0].resize(n); dec_[1].resize(n); }

    const int64_t start = framePos_[idx];
    const int skip = (int)((start - framePos_[0]) & 3);
    const int64_t aligned = start - skip;
    int64_t endPos = idx + 1 < (int)totalFrames_ ? framePos_[idx + 1] : dataEnd_;
    int64_t size = endPos - aligned;
    size = (size + 3) & ~(int64_t)3;
    // limite generoso: nem o pior caso de 32 bits por amostra chega a isso
    const int64_t maxSize = (int64_t)n * nch_ * 8 + 4096;
    if (size < 8 || size > maxSize) {
        std::fill(dec_[0].begin(), dec_[0].begin() + n, 0);
        std::fill(dec_[1].begin(), dec_[1].begin() + n, 0);
        return false;
    }
    data_.assign((size_t)size + 8, 0);
    src_->seek(aligned);
    src_->read(data_.data(), size);
    for (size_t i = 0; i + 3 < data_.size(); i += 4) {   // palavras de 32 bits little-endian lidas MSB primeiro
        std::swap(data_[i], data_[i + 3]);
        std::swap(data_[i + 1], data_[i + 2]);
    }
    end_ = (size_t)size + (version_ < 3950 ? 2 : 0);
    bodyStart_ = (size_t)skip;

    // 24 bits: conforme o codificador, os filtros e o preditor arredondam em 32 ou 64 bits
    // (0 = tudo 32, 1 = tudo 64, 2 = filtros 64 e preditor 32). O CRC do quadro diz qual.
    bool ok = unpack(n, bps_ == 24 ? lastInterim_ : 0);
    if (ok && bps_ == 24 && frameCrc(n) != crc_) {
        bool found = false;
        for (int m = 0; m < 3 && !found; m++) {
            if (m == lastInterim_) continue;
            if (unpack(n, m) && frameCrc(n) == crc_) { lastInterim_ = m; found = true; }
        }
        if (!found) ok = unpack(n, lastInterim_);
    }
    if (!ok) {
        std::fill(dec_[0].begin(), dec_[0].begin() + n, 0);
        std::fill(dec_[1].begin(), dec_[1].begin() + n, 0);
    }
    return ok;
}

int ApeDecoder::read(float* out, int maxFrames) {
    int done = 0;
    const float scale = 1.0f / (float)(1u << (bps_ - 1));
    while (done < maxFrames) {
        if (outPos_ >= outBlocks_) {
            if (curFrame_ + 1 >= (int)totalFrames_) break;
            decodeFrame(++curFrame_);   // quadro corrompido vira silêncio, a linha do tempo segue
            if (discard_ > 0) {
                outPos_ = (int)std::min<int64_t>(discard_, outBlocks_);
                discard_ -= outPos_;
            }
            continue;
        }
        int n = std::min(outBlocks_ - outPos_, maxFrames - done);
        for (int i = 0; i < n; i++)
            for (int c = 0; c < nch_; c++) {
                int32_t v = dec_[c][outPos_ + i];
                float s;
                if (bps_ == 8) s = (float)(((v + 0x80) & 0xff) - 128);
                else if (bps_ == 16) s = (float)(int16_t)v;
                else s = (float)((int32_t)((uint32_t)v << 8) >> 8);
                out[(size_t)(done + i) * nch_ + c] = s * scale;
            }
        outPos_ += n;
        done += n;
    }
    return done;
}

bool ApeDecoder::seek(int64_t frame) {
    if (frame < 0) frame = 0;
    int64_t idx = frame / blocksPerFrame_;
    if (idx >= (int64_t)totalFrames_) {
        curFrame_ = (int)totalFrames_ - 1;
        outBlocks_ = outPos_ = 0;
        discard_ = 0;
        return true;
    }
    curFrame_ = (int)idx - 1;
    outBlocks_ = outPos_ = 0;
    discard_ = frame - idx * blocksPerFrame_;
    return true;
}

} // namespace pm
