// PlayerMusica — codificador APE mínimo, só para gerar arquivos de teste do ApeDecoder.
// Não faz parte do app. Implementa o inverso exato do modelo de decodificação
// (filtros NN + preditor + codificador de faixa) para as versões 3.93–3.99.
//
// uso: ape_encode in.wav out.ape [nível 1000..5000] [versão 3930..3990] [blocos/quadro] [interim 0|1|2]
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>

namespace {

const uint16_t kOrders[5][3] = {{0, 0, 0}, {16, 0, 0}, {64, 0, 0}, {32, 256, 0}, {16, 256, 1280}};
const uint8_t kFrac[5][3] = {{0, 0, 0}, {11, 0, 0}, {11, 0, 0}, {10, 13, 0}, {11, 13, 15}};
const uint16_t kC3970[22] = {0, 14824, 28224, 39348, 47855, 53994, 58171, 60926, 62682, 63786, 64463,
                             64878, 65126, 65276, 65365, 65419, 65450, 65469, 65480, 65487, 65491, 65493};
const uint16_t kC3980[22] = {0, 19578, 36160, 48417, 56323, 60899, 63265, 64435, 64971, 65232, 65351,
                             65416, 65447, 65466, 65476, 65482, 65485, 65488, 65490, 65491, 65492, 65493};

template <typename T> int sgn(T x) { return (x < 0) - (x > 0); }

int version = 3990, level = 2000, interimMode = 0, bps = 16, nch = 2;

// ------------------------------------------------ codificador de faixa (Schindler)
struct RangeEnc {
    std::vector<uint8_t>* out;
    uint32_t low = 0, range = 1u << 31, help = 0, buffer = 0;
    bool first = true;
    void put(uint8_t b) { out->push_back(b); }
    void shift() {
        if (low < (0xFFu << 23)) {
            put((uint8_t)buffer);
            for (; help; help--) put(0xFF);
            buffer = low >> 23;
        } else if (low & (1u << 31)) {
            put((uint8_t)(buffer + 1));
            for (; help; help--) put(0x00);
            buffer = low >> 23;
        } else {
            help++;
        }
        range <<= 8;
        low = (low << 8) & ((1u << 31) - 1);
    }
    void normalize() { while (range <= (1u << 23)) shift(); }
    void encFreq(uint32_t tot, uint32_t width, uint32_t lo) {
        normalize();
        uint32_t r = range / tot;
        low += r * lo;
        range = r * width;
    }
    void encShift(int shift, uint32_t width, uint32_t lo) {
        normalize();
        uint32_t r = range >> shift;
        low += r * lo;
        range = r * width;
    }
    void bits(uint32_t v, int n) { encShift(n, 1, v); }
    void finish() {
        normalize();
        for (int i = 0; i < 5; i++) { range = 1; shift(); }
        put((uint8_t)buffer);
        for (; help; help--) put(0xFF);
        for (int i = 0; i < 4; i++) put(0);
    }
};

struct Rice { uint32_t k = 10, ksum = (1u << 10) * 16; };

void updRice(Rice& r, uint32_t x) {
    uint32_t lim = r.k ? 1u << (r.k + 4) : 0;
    r.ksum += ((x + 1) / 2) - ((r.ksum + 16) >> 5);
    if (r.ksum < lim) r.k--;
    else if (r.ksum >= (1u << (r.k + 5)) && r.k < 24) r.k++;
}

uint32_t toRice(int32_t v) { return v > 0 ? 2u * (uint32_t)v - 1 : (uint32_t)(-(int64_t)v * 2); }

void encSymbol(RangeEnc& rc, int s, const uint16_t* counts) {
    if (s >= 21) rc.encShift(16, 1, (uint32_t)(s - 63 + 65535));
    else rc.encShift(16, counts[s + 1] - counts[s], counts[s]);
}

void encValue3990(RangeEnc& rc, Rice& r, int32_t v) {
    uint32_t x = toRice(v);
    uint32_t pivot = std::max<uint32_t>(r.ksum >> 5, 1);
    uint32_t overflow = x / pivot, base = x % pivot;
    if (overflow >= 63) {
        encSymbol(rc, 63, kC3980);
        rc.bits(overflow >> 16, 16);
        rc.bits(overflow & 0xFFFF, 16);
    } else {
        encSymbol(rc, (int)overflow, kC3980);
    }
    if (pivot < 0x10000) {
        rc.encFreq(pivot, 1, base);
    } else {
        uint32_t hi = pivot;
        int bbits = 0;
        while (hi & ~0xFFFFu) { hi >>= 1; bbits++; }
        rc.encFreq(hi + 1, 1, base >> bbits);
        rc.encFreq(1u << bbits, 1, base & ((1u << bbits) - 1));
    }
    updRice(r, x);
}

void encValue3900(RangeEnc& rc, Rice& r, int32_t v) {
    uint32_t x = toRice(v);
    int tmpk = r.k < 1 ? 0 : (int)r.k - 1;
    uint32_t overflow = x >> tmpk;
    if (overflow >= 63 || (tmpk > 16 && version < 3910)) {
        // escape: k explícito com 5 bits e sem overflow
        int k = 0;
        while (k < 31 && (x >> k)) k++;
        if (version < 3910 && k > 16) k = std::max(k, 0);
        encSymbol(rc, 63, kC3970);
        rc.bits((uint32_t)k, 5);
        tmpk = k;
        overflow = 0;
    } else {
        encSymbol(rc, (int)overflow, kC3970);
    }
    uint32_t low = tmpk >= 32 ? x : x & ((tmpk ? (1u << tmpk) : 1u) - 1);
    if (tmpk == 0) low = 0;
    if (tmpk <= 16 || version < 3910) {
        rc.bits(low, tmpk);
    } else {
        rc.bits(low & 0xFFFF, 16);
        rc.bits(low >> 16, tmpk - 16);
    }
    updRice(r, x);
}

// ------------------------------------------------ filtro NN (inverso)
struct Filt {
    std::vector<int16_t> b;
    int order, frac, delay, adapt;
    uint32_t avg = 0;
    Filt(int o, int f) : b((size_t)o * 3 + 512, 0), order(o), frac(f), delay(o * 3), adapt(o * 2) {}
    // recebe a saída desejada, devolve a entrada do filtro
    int32_t inverse(int32_t out, bool interim) {
        int16_t* c = b.data();
        const int16_t* dl = c + delay - order;
        const int16_t* ad = c + adapt - order;
        uint32_t acc = 0;
        for (int j = 0; j < order; j++) acc += (uint32_t)((int32_t)c[j] * dl[j]);
        int32_t res = (int32_t)acc;
        const int32_t round = 1 << (frac - 1);
        int32_t pred = interim ? (int32_t)(((int64_t)res + round) >> frac) : (int32_t)((uint32_t)res + (uint32_t)round) >> frac;
        int32_t in = (int32_t)((uint32_t)out - (uint32_t)pred);
        int16_t mul = (int16_t)sgn(in);
        for (int j = 0; j < order; j++) c[j] = (int16_t)(c[j] + mul * ad[j]);
        int32_t r = out;
        c[delay++] = (int16_t)std::min(32767, std::max(-32768, r));
        if (version < 3980) {
            c[adapt] = r == 0 ? 0 : (int16_t)(((r >> 28) & 8) - 4);
            c[adapt - 4] >>= 1;
            c[adapt - 8] >>= 1;
        } else {
            uint32_t a = r < 0 ? 0u - (uint32_t)r : (uint32_t)r;
            c[adapt] = a ? (int16_t)(sgn(r) * (8 << ((a > avg * 3LL) + (a > (avg + avg / 3))))) : 0;
            avg += (uint32_t)((int32_t)(a - avg) / 16);
            c[adapt - 1] >>= 1;
            c[adapt - 2] >>= 1;
            c[adapt - 8] >>= 1;
        }
        adapt++;
        if (delay == order + 512 + order * 2) {
            memmove(c + order, c + delay - order * 2, sizeof(int16_t) * order * 2);
            delay = order * 3;
            adapt = order * 2;
        }
        return in;
    }
};

// ------------------------------------------------ preditores (inversos)
struct P64 {
    int64_t hist[562] = {};
    int pos = 0;
    int64_t lastA[2] = {}, filterA[2] = {}, filterB[2] = {};
    uint64_t cA[2][4], cB[2][5] = {};
    P64() { const int64_t init[4] = {360, 317, -109, 98}; for (int f = 0; f < 2; f++) for (int k = 0; k < 4; k++) cA[f][k] = (uint64_t)init[k]; }
    void next() { if (++pos == 512) { memmove(hist, hist + 512, sizeof(int64_t) * 50); pos = 0; } }
    int32_t invStereo(int32_t out, int f, int dA, int dB, int aA, int aB, bool interim) {
        int64_t* buf = hist + pos;
        buf[dA] = lastA[f];
        buf[aA] = sgn(buf[dA]);
        buf[dA - 1] = (int64_t)((uint64_t)buf[dA] - (uint64_t)buf[dA - 1]);
        buf[aA - 1] = sgn(buf[dA - 1]);
        int64_t pA = (int64_t)((uint64_t)buf[dA] * cA[f][0] + (uint64_t)buf[dA - 1] * cA[f][1] +
                               (uint64_t)buf[dA - 2] * cA[f][2] + (uint64_t)buf[dA - 3] * cA[f][3]);
        buf[dB] = (int64_t)((uint64_t)filterA[f ^ 1] - (uint64_t)((int64_t)((uint64_t)filterB[f] * 31ull) >> 5));
        buf[aB] = sgn(buf[dB]);
        buf[dB - 1] = (int64_t)((uint64_t)buf[dB] - (uint64_t)buf[dB - 1]);
        buf[aB - 1] = sgn(buf[dB - 1]);
        filterB[f] = filterA[f ^ 1];
        int64_t pB = (int64_t)((uint64_t)buf[dB] * cB[f][0] + (uint64_t)buf[dB - 1] * cB[f][1] +
                               (uint64_t)buf[dB - 2] * cB[f][2] + (uint64_t)buf[dB - 3] * cB[f][3] +
                               (uint64_t)buf[dB - 4] * cB[f][4]);
        int64_t la = (int64_t)out - ((int64_t)((uint64_t)filterA[f] * 31ull) >> 5);
        int32_t decoded;
        if (!interim) {
            int64_t a = (int32_t)pA, b = (int32_t)pB;
            int32_t P = (int32_t)(a + (b >> 1)) >> 10;
            decoded = (int32_t)((uint32_t)(int32_t)la - (uint32_t)P);
            lastA[f] = (int32_t)la;
        } else {
            int64_t P = (int64_t)((uint64_t)pA + (uint64_t)(pB >> 1)) >> 10;
            decoded = (int32_t)(la - P);
            lastA[f] = la;
        }
        filterA[f] = (int64_t)((uint64_t)lastA[f] + (uint64_t)((int64_t)((uint64_t)filterA[f] * 31ull) >> 5));
        int64_t s = sgn(decoded);
        for (int k = 0; k < 4; k++) cA[f][k] += (uint64_t)(buf[aA - k] * s);
        for (int k = 0; k < 5; k++) cB[f][k] += (uint64_t)(buf[aB - k] * s);
        return decoded;
    }
    int32_t invMono(int32_t out, bool interim) {
        int64_t* buf = hist + pos;
        int32_t cur = (int32_t)lastA[0];
        buf[50] = cur;
        buf[49] = (int64_t)((uint64_t)buf[50] - (uint64_t)buf[49]);
        int64_t pA = (int64_t)((uint64_t)buf[50] * cA[0][0] + (uint64_t)buf[49] * cA[0][1] +
                               (uint64_t)buf[48] * cA[0][2] + (uint64_t)buf[47] * cA[0][3]);
        int32_t newCur = (int32_t)((int64_t)out - ((int64_t)((uint64_t)filterA[0] * 31u) >> 5));
        int32_t A = interim ? (int32_t)((uint64_t)(int64_t)newCur - (uint64_t)(pA >> 10))
                            : (int32_t)((uint32_t)newCur - (uint32_t)((int32_t)pA >> 10));
        buf[18] = sgn(buf[50]);
        buf[17] = sgn(buf[49]);
        int64_t s = sgn(A);
        for (int k = 0; k < 4; k++) cA[0][k] += (uint64_t)(buf[18 - k] * s);
        next();
        filterA[0] = (int64_t)((uint64_t)(int64_t)newCur + (uint64_t)((int64_t)((uint64_t)filterA[0] * 31u) >> 5));
        lastA[0] = newCur;
        return A;
    }
};

struct P32 {
    int32_t hist[562] = {};
    int pos = 0;
    int32_t lastA[2] = {}, filterA[2] = {};
    uint32_t cA[2][4];
    P32() { const int32_t init[4] = {360, 317, -109, 98}; for (int f = 0; f < 2; f++) for (int k = 0; k < 4; k++) cA[f][k] = (uint32_t)init[k]; }
    void next() { if (++pos == 512) { memmove(hist, hist + 512, sizeof(int32_t) * 50); pos = 0; } }
    int32_t inv(int32_t out, int f, int dA) {
        int32_t* buf = hist + pos;
        buf[dA] = lastA[f];
        uint32_t d0 = (uint32_t)buf[dA], d1 = (uint32_t)buf[dA] - (uint32_t)buf[dA - 1];
        uint32_t d2 = (uint32_t)buf[dA - 1] - (uint32_t)buf[dA - 2], d3 = (uint32_t)buf[dA - 2] - (uint32_t)buf[dA - 3];
        int32_t pA = (int32_t)(d0 * cA[f][0] + d1 * cA[f][1] + d2 * cA[f][2] + d3 * cA[f][3]);
        int32_t la = (int32_t)((uint32_t)out - (uint32_t)((int32_t)((uint32_t)filterA[f] * 31u) >> 5));
        int32_t dec = (int32_t)((uint32_t)la - (uint32_t)(pA >> 9));
        lastA[f] = la;
        filterA[f] = out;
        int s = sgn(dec);
        cA[f][0] += (uint32_t)((((int32_t)d0 < 0) * 2 - 1) * s);
        cA[f][1] += (uint32_t)((((int32_t)d1 < 0) * 2 - 1) * s);
        cA[f][2] += (uint32_t)((((int32_t)d2 < 0) * 2 - 1) * s);
        cA[f][3] += (uint32_t)((((int32_t)d3 < 0) * 2 - 1) * s);
        return dec;
    }
};

uint32_t crcTab[256];

void put16(std::vector<uint8_t>& v, uint32_t x) { v.push_back(x & 255); v.push_back((x >> 8) & 255); }
void put32(std::vector<uint8_t>& v, uint32_t x) { put16(v, x & 0xFFFF); put16(v, x >> 16); }
void putBE32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 3; i >= 0; i--) v.push_back((x >> (8 * i)) & 255); }

// codifica um quadro; ch[c][i] são as amostras com sinal
void encodeFrame(std::vector<uint8_t>& S, const std::vector<int32_t>* ch, int n) {
    // CRC sobre a saída
    uint32_t crc = 0xFFFFFFFFu;
    for (int i = 0; i < n; i++)
        for (int c = 0; c < nch; c++) {
            int32_t v = ch[c][i];
            uint32_t u = bps == 8 ? (uint32_t)((v + 0x80) & 0xff) : (uint32_t)v;
            for (int k = 0; k < bps / 8; k++) crc = crcTab[(crc ^ (u >> (8 * k))) & 0xFF] ^ (crc >> 8);
        }
    crc = (~crc) >> 1;

    bool silent = true, pseudo = nch == 2;
    for (int i = 0; i < n; i++) {
        if (ch[0][i] || (nch == 2 && ch[1][i])) silent = false;
        if (nch == 2 && ch[0][i] != ch[1][i]) pseudo = false;
    }
    uint32_t flags = silent ? (nch == 2 ? 3u : 1u) : (pseudo ? 4u : 0u);
    putBE32(S, flags ? (crc | 0x80000000u) : crc);
    if (flags) putBE32(S, flags);
    if (silent) { for (int i = 0; i < 8; i++) S.push_back(0); return; }   // (o 1º byte do codificador de faixa é o byte que o decodificador ignora)

    const bool mono = nch == 1 || pseudo;
    const int fset = level / 1000 - 1;
    const bool fInterim = version >= 3950 && interimMode != 0, pInterim = version >= 3950 && interimMode == 1;
    std::vector<int32_t> e0(n), e1(mono ? 0 : n);
    if (mono) {
        for (int i = 0; i < n; i++) e0[i] = ch[0][i];
    } else {
        for (int i = 0; i < n; i++) {
            int32_t L = ch[0][i], R = ch[1][i];
            int32_t Y = R - L;
            e0[i] = Y;
            e1[i] = L + Y / 2;
        }
    }
    // preditor (inverso)
    if (version >= 3950) {
        P64 p;
        for (int i = 0; i < n; i++) {
            if (mono) e0[i] = p.invMono(e0[i], pInterim);
            else {
                e0[i] = p.invStereo(e0[i], 0, 50, 42, 18, 10, pInterim);
                e1[i] = p.invStereo(e1[i], 1, 34, 26, 14, 5, pInterim);
                p.next();
            }
        }
    } else {
        P32 p;
        for (int i = 0; i < n; i++) {
            if (mono) { e0[i] = p.inv(e0[i], 0, 50); p.next(); }
            else {
                // decodificador: d0 ← pred(Y = d1 entrada), d1 ← pred(X = d0 entrada)
                int32_t a = p.inv(e0[i], 0, 50), b = p.inv(e1[i], 1, 34);
                e0[i] = b;   // entrada X ficou em d0
                e1[i] = a;   // entrada Y ficou em d1
                p.next();
            }
        }
    }
    // filtros NN, do último nível para o primeiro
    for (int l = 2; l >= 0; l--) {
        if (!kOrders[fset][l]) continue;
        for (int c = 0; c < (mono ? 1 : 2); c++) {
            Filt f(kOrders[fset][l], kFrac[fset][l]);
            std::vector<int32_t>& e = c ? e1 : e0;
            for (int i = 0; i < n; i++) e[i] = f.inverse(e[i], fInterim);
        }
    }
    // entropia
    RangeEnc rc;
    rc.out = &S;
    rc.buffer = 0;
    Rice rx, ry;
    for (int i = 0; i < n; i++) {
        if (version >= 3990) {
            encValue3990(rc, ry, e0[i]);
            if (!mono) encValue3990(rc, rx, e1[i]);
        } else {
            encValue3900(rc, ry, e0[i]);
            if (!mono) encValue3900(rc, rx, e1[i]);
        }
    }
    rc.finish();
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) { fprintf(stderr, "uso: ape_encode in.wav out.ape [nível] [versão] [blocos/quadro] [interim]\n"); return 1; }
    for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1; crcTab[i] = c; }
    if (argc > 3) level = atoi(argv[3]);
    if (argc > 4) version = atoi(argv[4]);
    uint32_t bpf = version >= 3950 ? 73728 * 4 : 73728;
    if (argc > 5 && atoi(argv[5]) > 0) bpf = (uint32_t)atoi(argv[5]);
    if (argc > 6) interimMode = atoi(argv[6]);
    if (version < 3980) bpf = version >= 3950 ? 73728 * 4 : 73728;   // fixo nos cabeçalhos antigos

    FILE* f = fopen(argv[1], "rb");
    if (!f) return 1;
    std::vector<uint8_t> w;
    uint8_t tmp[65536];
    size_t r;
    while ((r = fread(tmp, 1, sizeof(tmp), f)) > 0) w.insert(w.end(), tmp, tmp + r);
    fclose(f);
    size_t p = 12, dataOff = 0, dataLen = 0;
    int rate = 44100;
    while (p + 8 <= w.size()) {
        uint32_t len = w[p + 4] | w[p + 5] << 8 | w[p + 6] << 16 | (uint32_t)w[p + 7] << 24;
        if (!memcmp(&w[p], "fmt ", 4)) {
            nch = w[p + 10] | w[p + 11] << 8;
            rate = w[p + 12] | w[p + 13] << 8 | w[p + 14] << 16 | w[p + 15] << 24;
            bps = w[p + 22] | w[p + 23] << 8;
        } else if (!memcmp(&w[p], "data", 4)) {
            dataOff = p + 8;
            dataLen = std::min<size_t>(len, w.size() - dataOff);
            break;
        }
        p += 8 + len + (len & 1);
    }
    const int bpsB = bps / 8;
    const size_t total = dataLen / (bpsB * nch);
    std::vector<int32_t> pcm[2];
    for (int c = 0; c < nch; c++) pcm[c].resize(total);
    for (size_t i = 0; i < total; i++)
        for (int c = 0; c < nch; c++) {
            const uint8_t* s = &w[dataOff + (i * nch + c) * bpsB];
            int32_t v;
            if (bps == 8) v = (int32_t)s[0] - 128;
            else if (bps == 16) v = (int16_t)(s[0] | s[1] << 8);
            else v = (int32_t)((uint32_t)(s[0] << 8 | s[1] << 16 | (uint32_t)s[2] << 24)) >> 8;
            pcm[c][i] = v;
        }

    const uint32_t frames = (uint32_t)((total + bpf - 1) / bpf);
    const uint32_t finalBlocks = (uint32_t)(total - (size_t)(frames - 1) * bpf);
    std::vector<uint8_t> S;
    std::vector<uint32_t> offs;
    for (uint32_t fr = 0; fr < frames; fr++) {
        offs.push_back((uint32_t)S.size());
        int n = fr == frames - 1 ? (int)finalBlocks : (int)bpf;
        std::vector<int32_t> ch[2];
        for (int c = 0; c < nch; c++) ch[c].assign(pcm[c].begin() + (size_t)fr * bpf, pcm[c].begin() + (size_t)fr * bpf + n);
        encodeFrame(S, ch, n);
    }
    while (S.size() % 4) S.push_back(0);

    std::vector<uint8_t> H;
    H.insert(H.end(), {'M', 'A', 'C', ' '});
    put16(H, (uint32_t)version);
    uint32_t headerLen;
    if (version >= 3980) {
        headerLen = 52 + 24 + frames * 4;
        put16(H, 0);
        put32(H, 52); put32(H, 24); put32(H, frames * 4); put32(H, 0);
        put32(H, (uint32_t)S.size()); put32(H, 0); put32(H, 0);
        for (int i = 0; i < 16; i++) H.push_back(0);
        put16(H, (uint32_t)level);
        put16(H, 32);            // cria o cabeçalho WAV na descompressão
        put32(H, bpf); put32(H, finalBlocks); put32(H, frames);
        put16(H, (uint32_t)bps); put16(H, (uint32_t)nch); put32(H, (uint32_t)rate);
    } else {
        headerLen = 32 + frames * 4;
        put16(H, (uint32_t)level);
        put16(H, 32u | (bps == 8 ? 1u : bps == 24 ? 8u : 0u));
        put16(H, (uint32_t)nch); put32(H, (uint32_t)rate);
        put32(H, 0); put32(H, 0);
        put32(H, frames); put32(H, finalBlocks);
    }
    for (uint32_t fr = 0; fr < frames; fr++) put32(H, headerLen + offs[fr]);
    // fluxo: palavras de 32 bits little-endian lidas MSB primeiro
    for (size_t i = 0; i < S.size(); i += 4) {
        H.push_back(S[i + 3]); H.push_back(S[i + 2]); H.push_back(S[i + 1]); H.push_back(S[i]);
    }
    FILE* o = fopen(argv[2], "wb");
    fwrite(H.data(), 1, H.size(), o);
    fclose(o);
    fprintf(stderr, "%u quadros, %zu bytes (%.1f%%)\n", frames, H.size(), 100.0 * H.size() / (double)dataLen);
    return 0;
}
