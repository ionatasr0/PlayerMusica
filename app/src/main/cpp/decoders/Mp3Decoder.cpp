// PlayerMusica — decoder MP3 Layer III escrito do zero (ISO/IEC 11172-3 e 13818-3).
#include "Mp3Decoder.h"
#include <algorithm>
#include <cmath>
#include <mutex>

namespace pm {

namespace {
#include "mp3_tables.inc"

const int kBitrate[2][15] = {
    {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320},   // MPEG-1
    {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},       // MPEG-2/2.5
};
const int kRates[9] = {44100, 48000, 32000, 22050, 24000, 16000, 11025, 12000, 8000};

// Limites das bandas de fator de escala (índice de linha) por taxa.
const int kSfbLong[9][23] = {
    {0,4,8,12,16,20,24,30,36,44,52,62,74,90,110,134,162,196,238,288,342,418,576},
    {0,4,8,12,16,20,24,30,36,42,50,60,72,88,106,128,156,190,230,276,330,384,576},
    {0,4,8,12,16,20,24,30,36,44,54,66,82,102,126,156,194,240,296,364,448,550,576},
    {0,6,12,18,24,30,36,44,54,66,80,96,116,140,168,200,238,284,336,396,464,522,576},
    {0,6,12,18,24,30,36,44,54,66,80,96,114,136,162,194,232,278,332,394,464,540,576},
    {0,6,12,18,24,30,36,44,54,66,80,96,116,140,168,200,238,284,336,396,464,522,576},
    {0,6,12,18,24,30,36,44,54,66,80,96,116,140,168,200,238,284,336,396,464,522,576},
    {0,6,12,18,24,30,36,44,54,66,80,96,116,140,168,200,238,284,336,396,464,522,576},
    {0,12,24,36,48,60,72,88,108,132,160,192,232,280,336,400,476,566,568,570,572,574,576},
};
const int kSfbShort[9][14] = {
    {0,4,8,12,16,22,30,40,52,66,84,106,136,192},
    {0,4,8,12,16,22,28,38,50,64,80,100,126,192},
    {0,4,8,12,16,22,30,42,58,78,104,138,180,192},
    {0,4,8,12,18,24,32,42,56,74,100,132,174,192},
    {0,4,8,12,18,26,36,48,62,80,104,136,180,192},
    {0,4,8,12,18,26,36,48,62,80,104,134,174,192},
    {0,4,8,12,18,26,36,48,62,80,104,134,174,192},
    {0,4,8,12,18,26,36,48,62,80,104,134,174,192},
    {0,8,16,24,36,52,72,96,124,160,162,164,166,192},
};
const int kPretab[22] = {0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,2,2,3,3,3,2,0};
const int kSlen[2][16] = {{0,0,0,0,3,1,1,1,2,2,2,3,3,3,4,4}, {0,1,2,3,0,1,2,3,1,2,3,1,2,3,2,3}};
const int kLsfNrSfb[6][3][4] = {
    {{6,5,5,5},{9,9,9,9},{6,9,9,9}},
    {{6,5,7,3},{9,9,12,6},{6,9,12,6}},
    {{11,10,0,0},{18,18,0,0},{15,18,0,0}},
    {{7,7,7,0},{12,12,12,0},{6,15,12,0}},
    {{6,6,6,3},{12,9,9,6},{6,12,9,6}},
    {{8,8,5,0},{15,12,9,0},{6,18,9,0}},
};

// ---- tabelas calculadas uma vez
struct Tables {
    float pow43[8207];
    float cosLong[36][18];
    float cosShort[12][6];
    float win[4][36];
    float winShort[12];
    float cs[8], ca[8];
    float synthN[64][32];
    // Árvores de Huffman: nós [n][2]; valor < 0 é folha (-(v+1)).
    std::vector<int16_t> tree[34];
    int linbits[34];
    int base[34];

    Tables() {
        for (int i = 0; i < 8207; i++) pow43[i] = (float)std::pow((double)i, 4.0 / 3.0);
        for (int i = 0; i < 36; i++)
            for (int k = 0; k < 18; k++)
                cosLong[i][k] = (float)std::cos(M_PI / 72.0 * (2 * i + 1 + 18) * (2 * k + 1));
        for (int i = 0; i < 12; i++)
            for (int k = 0; k < 6; k++)
                cosShort[i][k] = (float)std::cos(M_PI / 24.0 * (2 * i + 1 + 6) * (2 * k + 1));
        for (int i = 0; i < 36; i++) win[0][i] = (float)std::sin(M_PI / 36 * (i + 0.5));
        for (int i = 0; i < 18; i++) win[1][i] = (float)std::sin(M_PI / 36 * (i + 0.5));
        for (int i = 18; i < 24; i++) win[1][i] = 1.f;
        for (int i = 24; i < 30; i++) win[1][i] = (float)std::sin(M_PI / 12 * (i + 0.5 - 18));
        for (int i = 30; i < 36; i++) win[1][i] = 0.f;
        for (int i = 0; i < 36; i++) win[2][i] = 0.f;   // não usado (curto)
        for (int i = 0; i < 6; i++) win[3][i] = 0.f;
        for (int i = 6; i < 12; i++) win[3][i] = (float)std::sin(M_PI / 12 * (i + 0.5 - 6));
        for (int i = 12; i < 18; i++) win[3][i] = 1.f;
        for (int i = 18; i < 36; i++) win[3][i] = (float)std::sin(M_PI / 36 * (i + 0.5));
        for (int i = 0; i < 12; i++) winShort[i] = (float)std::sin(M_PI / 12 * (i + 0.5));
        const double ci[8] = {-0.6, -0.535, -0.33, -0.185, -0.095, -0.041, -0.0142, -0.0037};
        for (int i = 0; i < 8; i++) {
            double sq = std::sqrt(1.0 + ci[i] * ci[i]);
            cs[i] = (float)(1.0 / sq);
            ca[i] = (float)(ci[i] / sq);
        }
        for (int i = 0; i < 64; i++)
            for (int k = 0; k < 32; k++)
                synthN[i][k] = (float)std::cos((16 + i) * (2 * k + 1) * M_PI / 64.0);

        const uint16_t* codes[34] = {};
        const uint8_t* lens[34] = {};
        int sizes[34] = {};
        auto set = [&](int t, const uint16_t* c, const uint8_t* l, int n) { codes[t] = c; lens[t] = l; sizes[t] = n; };
        set(1, kHuffCode1, kHuffLen1, 256); set(2, kHuffCode2, kHuffLen2, 256); set(3, kHuffCode3, kHuffLen3, 256);
        set(5, kHuffCode5, kHuffLen5, 256); set(6, kHuffCode6, kHuffLen6, 256); set(7, kHuffCode7, kHuffLen7, 256);
        set(8, kHuffCode8, kHuffLen8, 256); set(9, kHuffCode9, kHuffLen9, 256); set(10, kHuffCode10, kHuffLen10, 256);
        set(11, kHuffCode11, kHuffLen11, 256); set(12, kHuffCode12, kHuffLen12, 256); set(13, kHuffCode13, kHuffLen13, 256);
        set(15, kHuffCode15, kHuffLen15, 256); set(16, kHuffCode16, kHuffLen16, 256); set(24, kHuffCode24, kHuffLen24, 256);
        set(32, kHuffCode32, kHuffLen32, 16); set(33, kHuffCode33, kHuffLen33, 16);
        const int lb16[8] = {1, 2, 3, 4, 6, 8, 10, 13};
        const int lb24[8] = {4, 5, 6, 7, 8, 9, 11, 13};
        for (int t = 0; t < 34; t++) { linbits[t] = 0; base[t] = t; }
        for (int t = 16; t < 24; t++) { base[t] = 16; linbits[t] = lb16[t - 16]; }
        for (int t = 24; t < 32; t++) { base[t] = 24; linbits[t] = lb24[t - 24]; }
        for (int t = 0; t < 34; t++) {
            if (!codes[t]) continue;
            std::vector<int16_t>& tr = tree[t];
            tr.assign(2, 0);   // raiz
            for (int v = 0; v < sizes[t]; v++) {
                int len = lens[t][v];
                if (!len) continue;
                int node = 0;
                for (int b = len - 1; b >= 0; b--) {
                    int bit = (codes[t][v] >> b) & 1;
                    if (b == 0) { tr[node * 2 + bit] = (int16_t)-(v + 1); break; }
                    int nx = tr[node * 2 + bit];
                    if (nx <= 0) {
                        nx = (int)tr.size() / 2;
                        tr[node * 2 + bit] = (int16_t)nx;
                        tr.push_back(0); tr.push_back(0);
                    }
                    node = nx;
                }
            }
        }
    }
};

const Tables& T() {
    static Tables* t = new Tables();
    return *t;
}

// ---- leitor de bits sobre buffer em memória (com folga de zeros no fim)
inline uint32_t getBits(const uint8_t* d, int* pos, int n) {
    if (n == 0) return 0;
    int p = *pos;
    const uint8_t* q = d + (p >> 3);
    uint32_t w = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
    uint64_t w64 = ((uint64_t)w << 8 | q[4]) << (p & 7);
    *pos = p + n;
    return (uint32_t)((w64 >> (40 - n)) & ((1ull << n) - 1));
}
inline int getBit(const uint8_t* d, int* pos) {
    int p = (*pos)++;
    return (d[p >> 3] >> (7 - (p & 7))) & 1;
}

inline int huffDecode(const std::vector<int16_t>& tr, const uint8_t* d, int* pos) {
    int node = 0;
    for (int guard = 0; guard < 32; guard++) {
        int nx = tr[node * 2 + getBit(d, pos)];
        if (nx < 0) return -nx - 1;
        if (nx == 0) return 0;     // código inválido
        node = nx;
    }
    return 0;
}

int sideInfoSize(const Mp3Decoder::Header& h) {
    if (!h.lsf) return h.channels == 1 ? 17 : 32;
    return h.channels == 1 ? 9 : 17;
}

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
} // namespace

Mp3Decoder::Mp3Decoder() { T(); }

bool Mp3Decoder::parseHeader(uint32_t h, Header* o) {
    if ((h >> 21) != 0x7FF) return false;
    int ver = (h >> 19) & 3;
    int layer = (h >> 17) & 3;
    int br = (h >> 12) & 15;
    int sr = (h >> 10) & 3;
    if (ver == 1 || layer != 1 || br == 0 || br == 15 || sr == 3 || (h & 3) == 2) return false;
    o->lsf = ver != 3;
    o->mpeg25 = ver == 0;
    o->srIndex = (ver == 3 ? 0 : ver == 2 ? 3 : 6) + sr;
    o->sampleRate = kRates[o->srIndex];
    o->bitrate = kBitrate[o->lsf][br];
    o->crc = !((h >> 16) & 1);
    o->padding = (h >> 9) & 1;
    o->mode = (h >> 6) & 3;
    o->modeExt = (h >> 4) & 3;
    o->channels = o->mode == 3 ? 1 : 2;
    o->spf = o->lsf ? 576 : 1152;
    o->frameLen = (o->lsf ? 72000 : 144000) * o->bitrate / o->sampleRate + o->padding;
    return true;
}

bool Mp3Decoder::open(Source* src, std::string* error) {
    src_ = src;
    const int64_t size = src->size();
    uint8_t b[10];
    int64_t start = 0;
    src->seek(0);
    // pula tags ID3v2 (pode haver mais de uma)
    while (src->readFully(b, 10) && memcmp(b, "ID3", 3) == 0) {
        int64_t sz = (b[6] & 0x7f) << 21 | (b[7] & 0x7f) << 14 | (b[8] & 0x7f) << 7 | (b[9] & 0x7f);
        start += 10 + sz + ((b[5] & 0x10) ? 10 : 0);
        src->seek(start);
    }
    int64_t end = size;
    if (size > 128) {                                   // ID3v1 no fim
        char tag[3];
        src->seek(size - 128);
        if (src->readFully(tag, 3) && memcmp(tag, "TAG", 3) == 0) end -= 128;
    }
    if (end > 32) {                                     // APEv2 no fim
        char ape[8];
        src->seek(end - 32);
        if (src->readFully(ape, 8) && memcmp(ape, "APETAGEX", 8) == 0) {
            src->skip(4);
            uint32_t tsz = src->readLE32();
            end -= tsz + 32 > (uint32_t)end ? 0 : tsz + 32;
            src->seek(end - 32); // pode haver cabeçalho do APE: o tamanho já o exclui
        }
    }

    // encontra o primeiro frame válido seguido de outro frame válido compatível
    auto validAt = [&](int64_t pos, Header* h) -> bool {
        uint8_t hb[4];
        src->seek(pos);
        if (!src->readFully(hb, 4)) return false;
        return parseHeader(be32(hb), h);
    };
    int64_t pos = start;
    Header h;
    bool found = false;
    const int64_t searchLimit = std::min<int64_t>(end, start + 1024 * 1024);
    std::vector<uint8_t> scan(65536);
    for (int64_t base = start; base < searchLimit && !found;) {
        src->seek(base);
        int64_t n = src->read(scan.data(), (int64_t)scan.size());
        if (n < 4) break;
        for (int i = 0; i + 3 < n; i++) {
            if (scan[i] != 0xFF || (scan[i + 1] & 0xE0) != 0xE0) continue;
            Header h1, h2;
            if (!parseHeader(be32(&scan[i]), &h1)) continue;
            int64_t p = base + i;
            if (p + h1.frameLen + 4 <= end) {
                if (!validAt(p + h1.frameLen, &h2) || h2.sampleRate != h1.sampleRate || h2.lsf != h1.lsf) continue;
            }
            pos = p; h = h1; found = true;
            break;
        }
        base += n - 3;
    }
    if (!found) { *error = "nenhum frame MP3 Layer III válido"; return false; }
    first_ = h;

    // Cabeçalho Xing/Info + LAME ou VBRI no primeiro frame?
    int64_t encDelay = -1, encPadding = 0;
    bool infoFrame = false;
    {
        std::vector<uint8_t> f(h.frameLen + 8, 0);
        src->seek(pos);
        src->read(f.data(), h.frameLen);
        int off = 4 + sideInfoSize(h);
        if (memcmp(&f[off], "Xing", 4) == 0 || memcmp(&f[off], "Info", 4) == 0) {
            infoFrame = true;
            uint32_t flags = be32(&f[off + 4]);
            int p = off + 8;
            if (flags & 1) p += 4;
            if (flags & 2) p += 4;
            if (flags & 4) p += 100;
            if (flags & 8) p += 4;
            if (p + 24 <= h.frameLen && (memcmp(&f[p], "LAME", 4) == 0 || memcmp(&f[p], "Lavf", 4) == 0 || memcmp(&f[p], "Lavc", 4) == 0)) {
                const uint8_t* q = &f[p + 21];
                encDelay = (q[0] << 4) | (q[1] >> 4);
                encPadding = ((q[1] & 15) << 8) | q[2];
            }
        } else if (memcmp(&f[4 + 32], "VBRI", 4) == 0) {
            infoFrame = true;
        }
    }

    // Índice de frames (leitura sequencial só dos cabeçalhos).
    offsets_.clear();
    int64_t p = infoFrame ? pos + h.frameLen : pos;
    while (p + 4 <= end) {
        Header fh;
        if (validAt(p, &fh) && fh.sampleRate == h.sampleRate && fh.lsf == h.lsf && p + fh.frameLen <= end + 1) {
            offsets_.push_back(p);
            p += fh.frameLen;
            continue;
        }
        // perdeu o sincronismo: procura adiante (lixo no meio do arquivo)
        bool ok = false;
        for (int64_t q = p + 1; q + 4 <= end && q < p + 65536; q++) {
            Header a, c;
            if (validAt(q, &a) && a.sampleRate == h.sampleRate && a.lsf == h.lsf &&
                (q + a.frameLen + 4 > end || (validAt(q + a.frameLen, &c) && c.sampleRate == h.sampleRate))) {
                p = q; ok = true; break;
            }
        }
        if (!ok) break;
    }
    if (offsets_.empty()) { *error = "MP3 sem frames de áudio"; return false; }
    offsets_.push_back(p);   // sentinela: fim do último frame

    const int64_t nFrames = (int64_t)offsets_.size() - 1;
    const int64_t decodedTotal = nFrames * h.spf;
    if (encDelay >= 0) {
        skipStart_ = encDelay + 529;
        endDecoded_ = std::max<int64_t>(skipStart_, decodedTotal - encPadding + 529);
    } else {
        skipStart_ = 0;
        endDecoded_ = decodedTotal;
    }
    info_.sampleRate = h.sampleRate;
    info_.channels = h.channels;
    info_.bitsPerSample = 0;
    info_.totalFrames = endDecoded_ - skipStart_;
    info_.codec = h.lsf ? (h.mpeg25 ? "MP3 (MPEG-2.5)" : "MP3 (MPEG-2)") : "MP3";
    int64_t bytes = offsets_.back() - offsets_.front();
    info_.bitrateKbps = info_.totalFrames > 0 ? (int)(bytes * 8 * h.sampleRate / std::max<int64_t>(1, decodedTotal) / 1000) : h.bitrate;
    pcm_.assign((size_t)1152 * 2, 0.f);
    frameBuf_.assign(2048, 0);
    res_.reserve(8192);
    seek(0);
    return true;
}

void Mp3Decoder::resetState() {
    res_.clear();
    memset(overlap_, 0, sizeof(overlap_));
    memset(v_, 0, sizeof(v_));
    vOff_[0] = vOff_[1] = 0;
    pcmPos_ = pcmEnd_ = 0;
}

bool Mp3Decoder::seek(int64_t target) {
    if (target < 0) target = 0;
    if (target > info_.totalFrames) target = info_.totalFrames;
    resetState();
    const int spf = first_.spf;
    int64_t decoded = target + skipStart_;
    int64_t k = std::min<int64_t>(decoded / spf, (int64_t)offsets_.size() - 1);
    // pré-roll: frames anteriores suficientes para o reservatório de bits (≤ 511 bytes)
    // e para o estado de overlap/síntese.
    int64_t ks = k, acc = 0;
    while (ks > 0 && (acc < 1024 || k - ks < 2)) {
        ks--;
        acc += offsets_[ks + 1] - offsets_[ks];
    }
    curFrame_ = ks;
    minDecoded_ = decoded;
    return true;
}

int Mp3Decoder::read(float* out, int maxFrames) {
    const int nch = info_.channels;
    const int spf = first_.spf;
    const int64_t nFrames = (int64_t)offsets_.size() - 1;
    int done = 0;
    while (done < maxFrames) {
        if (pcmPos_ >= pcmEnd_) {
            if (curFrame_ >= nFrames) break;
            int64_t decStart = curFrame_ * spf;
            if (decStart >= endDecoded_) break;
            decodeFrame(curFrame_, pcm_.data());
            curFrame_++;
            int64_t a = std::max<int64_t>(decStart, minDecoded_);
            int64_t b = std::min<int64_t>(decStart + spf, endDecoded_);
            if (b <= a) { pcmPos_ = pcmEnd_ = 0; continue; }
            pcmPos_ = (int)(a - decStart);
            pcmEnd_ = (int)(b - decStart);
            continue;
        }
        int n = std::min(pcmEnd_ - pcmPos_, maxFrames - done);
        memcpy(out + (size_t)done * nch, pcm_.data() + (size_t)pcmPos_ * nch, sizeof(float) * n * nch);
        pcmPos_ += n; done += n;
    }
    return done;
}

// ------------------------------------------------------------------ frame
bool Mp3Decoder::decodeFrame(int64_t index, float* pcm) {
    const int64_t off = offsets_[index];
    int len = (int)(offsets_[index + 1] - off);
    Header h;
    uint8_t hb[4];
    src_->seek(off);
    if (len < 4 || !src_->readFully(hb, 4) || !parseHeader(be32(hb), &h) || h.channels != info_.channels) {
        memset(pcm, 0, sizeof(float) * first_.spf * info_.channels);
        return false;
    }
    len = std::min(len, h.frameLen);
    hdr_ = h;
    if ((int)frameBuf_.size() < len + 8) frameBuf_.resize(len + 8);
    uint8_t* f = frameBuf_.data();
    int got = (int)src_->read(f, len - 4);
    memset(f + std::max(0, got), 0, 8);
    int p = h.crc ? 2 : 0;
    const int sis = sideInfoSize(h);
    if (p + sis > got) { memset(pcm, 0, sizeof(float) * h.spf * h.channels); return false; }

    // ---- side info
    const uint8_t* si = f + p;
    int sp = 0;
    const int nch = h.channels;
    const int ngr = h.lsf ? 1 : 2;
    if (!h.lsf) {
        mainDataBegin_ = (int)getBits(si, &sp, 9);
        getBits(si, &sp, nch == 1 ? 5 : 3);
        for (int c = 0; c < nch; c++)
            for (int b = 0; b < 4; b++) scfsi_[c][b] = (int)getBits(si, &sp, 1);
    } else {
        mainDataBegin_ = (int)getBits(si, &sp, 8);
        getBits(si, &sp, nch == 1 ? 1 : 2);
    }
    for (int g = 0; g < ngr; g++) {
        for (int c = 0; c < nch; c++) {
            Granule& G = gr_[g][c];
            G.part23 = (int)getBits(si, &sp, 12);
            G.bigValues = std::min((int)getBits(si, &sp, 9), 288);
            G.globalGain = (int)getBits(si, &sp, 8);
            G.sfCompress = (int)getBits(si, &sp, h.lsf ? 9 : 4);
            G.winSwitch = (int)getBits(si, &sp, 1);
            if (G.winSwitch) {
                G.blockType = (int)getBits(si, &sp, 2);
                G.mixed = (int)getBits(si, &sp, 1);
                G.table[0] = (int)getBits(si, &sp, 5);
                G.table[1] = (int)getBits(si, &sp, 5);
                G.table[2] = 0;
                for (int w = 0; w < 3; w++) G.subGain[w] = (int)getBits(si, &sp, 3);
                if (G.blockType == 0) G.blockType = 1;   // inválido; trata como "start"
                const int* sl = kSfbLong[h.srIndex];
                const int* ss = kSfbShort[h.srIndex];
                G.region0 = (G.blockType == 2) ? ss[3] * 3 : sl[8];
                G.region1 = 576;
            } else {
                G.blockType = 0; G.mixed = 0;
                for (int t = 0; t < 3; t++) G.table[t] = (int)getBits(si, &sp, 5);
                int r0 = (int)getBits(si, &sp, 4), r1 = (int)getBits(si, &sp, 3);
                const int* sl = kSfbLong[h.srIndex];
                G.region0 = sl[std::min(r0 + 1, 22)];
                G.region1 = sl[std::min(r0 + r1 + 2, 22)];
                G.subGain[0] = G.subGain[1] = G.subGain[2] = 0;
            }
            G.preflag = h.lsf ? 0 : (int)getBits(si, &sp, 1);
            G.sfScale = (int)getBits(si, &sp, 1);
            G.count1Table = (int)getBits(si, &sp, 1);
        }
    }

    // ---- reservatório de bits
    const int mainLen = got - p - sis;
    const uint8_t* mainData = f + p + sis;
    const bool canDecode = mainDataBegin_ <= (int)res_.size();
    int startByte = (int)res_.size() - mainDataBegin_;
    res_.insert(res_.end(), mainData, mainData + std::max(0, mainLen));
    const int totalBits = (int)res_.size() * 8;
    res_.insert(res_.end(), 8, 0);                    // folga para o leitor de bits
    if (!canDecode) {
        memset(pcm, 0, sizeof(float) * h.spf * nch);
    } else {
        int bitPos = startByte * 8;
        for (int g = 0; g < ngr; g++)
            decodeGranule(res_.data(), totalBits, &bitPos, g, pcm + (size_t)g * 576 * nch, nch);
    }
    res_.resize(res_.size() - 8);
    if (res_.size() > 4096) res_.erase(res_.begin(), res_.end() - 2048);
    return canDecode;
}

void Mp3Decoder::decodeGranule(const uint8_t* data, int dataBits, int* bitPos, int gr, float* pcm, int nch) {
    for (int c = 0; c < nch; c++) {
        int start = *bitPos;
        int end = std::min(start + gr_[gr][c].part23, dataBits);
        int pos = start;
        readScalefactors(data, &pos, gr, c);
        huffmanDecode(data, &pos, end, gr, c);
        *bitPos = start + gr_[gr][c].part23;
        requantize(gr, c);
    }
    if (nch == 2) stereo(gr);
    for (int c = 0; c < nch; c++) {
        reorder(gr, c);
        antialias(gr, c);
        hybrid(gr, c);
        synthesis(c, pcm + c, nch);
    }
}

int Mp3Decoder::readScalefactors(const uint8_t* d, int* pos, int gr, int ch) {
    const Granule& G = gr_[gr][ch];
    const int start = *pos;
    if (!hdr_.lsf) {
        const int s1 = kSlen[0][G.sfCompress], s2 = kSlen[1][G.sfCompress];
        if (G.winSwitch && G.blockType == 2) {
            if (G.mixed) {
                for (int b = 0; b < 8; b++) sfL_[ch][b] = (int)getBits(d, pos, s1);
                for (int b = 3; b < 12; b++)
                    for (int w = 0; w < 3; w++) sfS_[ch][b][w] = (int)getBits(d, pos, b < 6 ? s1 : s2);
            } else {
                for (int b = 0; b < 12; b++)
                    for (int w = 0; w < 3; w++) sfS_[ch][b][w] = (int)getBits(d, pos, b < 6 ? s1 : s2);
            }
            for (int w = 0; w < 3; w++) sfS_[ch][12][w] = 0;
        } else {
            static const int bands[5] = {0, 6, 11, 16, 21};
            for (int g = 0; g < 4; g++) {
                if (gr == 1 && scfsi_[ch][g]) continue;   // reaproveita o granule 0
                int bits = g < 2 ? s1 : s2;
                for (int b = bands[g]; b < bands[g + 1]; b++) sfL_[ch][b] = (int)getBits(d, pos, bits);
            }
            sfL_[ch][21] = 0;
        }
        for (int b = 0; b < 22; b++) isIllegalL_[b] = 7;
        for (int b = 0; b < 13; b++) isIllegalS_[b] = 7;
    } else {
        // MPEG-2 LSF
        int slen[4] = {0, 0, 0, 0}, tbl;
        int sfc = G.sfCompress;
        const bool isRight = ch == 1 && (hdr_.mode == 1) && (hdr_.modeExt & 1);
        int preflag = 0;
        if (!isRight) {
            if (sfc < 400) { slen[0] = (sfc >> 4) / 5; slen[1] = (sfc >> 4) % 5; slen[2] = (sfc & 15) >> 2; slen[3] = sfc & 3; tbl = 0; }
            else if (sfc < 500) { sfc -= 400; slen[0] = (sfc >> 2) / 5; slen[1] = (sfc >> 2) % 5; slen[2] = sfc & 3; tbl = 1; }
            else { sfc -= 500; slen[0] = sfc / 3; slen[1] = sfc % 3; tbl = 2; preflag = 1; }
        } else {
            lsfIntensityScale_ = sfc & 1;
            int isc = sfc >> 1;
            if (isc < 180) { slen[0] = isc / 36; slen[1] = (isc % 36) / 6; slen[2] = (isc % 36) % 6; tbl = 3; }
            else if (isc < 244) { isc -= 180; slen[0] = (isc % 64) >> 4; slen[1] = (isc % 16) >> 2; slen[2] = isc % 4; tbl = 4; }
            else { isc -= 244; slen[0] = isc / 3; slen[1] = isc % 3; tbl = 5; }
        }
        gr_[gr][ch].preflag = preflag;
        const int btype = (G.winSwitch && G.blockType == 2) ? (G.mixed ? 2 : 1) : 0;
        const int* nr = kLsfNrSfb[tbl][btype];
        int vals[40], illeg[40], k = 0;
        for (int part = 0; part < 4; part++)
            for (int i = 0; i < nr[part]; i++) {
                vals[k] = (int)getBits(d, pos, slen[part]);
                illeg[k] = (1 << slen[part]) - 1;
                k++;
            }
        while (k < 40) { vals[k] = 0; illeg[k] = 0; k++; }
        k = 0;
        if (btype == 0) {
            for (int b = 0; b < 21; b++) { sfL_[ch][b] = vals[k]; isIllegalL_[b] = illeg[k]; k++; }
            sfL_[ch][21] = 0; isIllegalL_[21] = isIllegalL_[20];
        } else {
            int sb0 = 0;
            if (btype == 2) {
                for (int b = 0; b < 6; b++) { sfL_[ch][b] = vals[k]; isIllegalL_[b] = illeg[k]; k++; }
                sb0 = 3;
            }
            for (int b = sb0; b < 12; b++)
                for (int w = 0; w < 3; w++) { sfS_[ch][b][w] = vals[k]; isIllegalS_[b] = illeg[k]; k++; }
            for (int w = 0; w < 3; w++) sfS_[ch][12][w] = 0;
            isIllegalS_[12] = isIllegalS_[11];
        }
    }
    return *pos - start;
}

void Mp3Decoder::huffmanDecode(const uint8_t* d, int* pos, int end, int gr, int ch) {
    const Tables& t = T();
    const Granule& G = gr_[gr][ch];
    int* ix = ix_[ch];
    int bigEnd = std::min(G.bigValues * 2, 576);
    int r0 = std::min(G.region0, bigEnd), r1 = std::min(G.region1, bigEnd);
    int i = 0;
    for (; i < bigEnd; i += 2) {
        int tn = i < r0 ? G.table[0] : i < r1 ? G.table[1] : G.table[2];
        const int bt = t.base[tn];
        if (t.tree[bt].empty()) { ix[i] = ix[i + 1] = 0; continue; }
        int v = huffDecode(t.tree[bt], d, pos);
        int x = v >> 4, y = v & 15;
        const int lb = t.linbits[tn];
        if (lb && x == 15) x += (int)getBits(d, pos, lb);
        if (x && getBit(d, pos)) x = -x;
        if (lb && y == 15) y += (int)getBits(d, pos, lb);
        if (y && getBit(d, pos)) y = -y;
        ix[i] = x; ix[i + 1] = y;
    }
    if (*pos > end) {   // dados corrompidos
        for (int k = 0; k < 576; k++) ix[k] = 0;
        nonzero_[ch] = 0;
        *pos = end;
        return;
    }
    const std::vector<int16_t>& qt = t.tree[G.count1Table ? 33 : 32];
    while (i + 4 <= 576 && *pos < end) {
        int v = huffDecode(qt, d, pos);
        int q[4] = {(v >> 3) & 1, (v >> 2) & 1, (v >> 1) & 1, v & 1};
        for (int k = 0; k < 4; k++) if (q[k] && getBit(d, pos)) q[k] = -q[k];
        if (*pos > end) break;   // passou do fim: descarta a quádrupla
        ix[i] = q[0]; ix[i + 1] = q[1]; ix[i + 2] = q[2]; ix[i + 3] = q[3];
        i += 4;
    }
    int nz = i;
    for (; i < 576; i++) ix[i] = 0;
    while (nz > 0 && ix[nz - 1] == 0) nz--;
    nonzero_[ch] = nz;
}

void Mp3Decoder::requantize(int gr, int ch) {
    const Tables& t = T();
    const Granule& G = gr_[gr][ch];
    const int* ix = ix_[ch];
    float* xr = xr_[ch];
    const int* sl = kSfbLong[hdr_.srIndex];
    const int* ss = kSfbShort[hdr_.srIndex];
    const float mult = G.sfScale ? 1.f : 0.5f;
    const float gain = 0.25f * (float)(G.globalGain - 210);
    const int nz = nonzero_[ch];
    auto q = [&](int i, float scale) {
        int v = ix[i];
        if (v == 0) { xr[i] = 0.f; return; }
        float m = t.pow43[v < 0 ? std::min(-v, 8206) : std::min(v, 8206)] * scale;
        xr[i] = v < 0 ? -m : m;
    };
    if (G.winSwitch && G.blockType == 2) {
        int line = 0;
        int sfbStart = 0;
        if (G.mixed) {
            const int longBands = hdr_.lsf ? 6 : 8;
            for (int b = 0; b < longBands; b++) {
                float sc = std::exp2(gain - mult * (float)(sfL_[ch][b] + G.preflag * kPretab[b]));
                for (int i = sl[b]; i < sl[b + 1]; i++) q(i, sc);
            }
            line = sl[longBands];
            sfbStart = 3;
        }
        for (int b = sfbStart; b < 13; b++) {
            int width = ss[b + 1] - ss[b];
            for (int w = 0; w < 3; w++) {
                float sc = std::exp2(gain - 2.f * (float)G.subGain[w] - mult * (float)sfS_[ch][b][w]);
                for (int i = 0; i < width && line < 576; i++, line++) q(line, sc);
            }
        }
        for (; line < 576; line++) xr[line] = 0.f;
    } else {
        for (int b = 0; b < 22; b++) {
            if (sl[b] >= nz) { for (int i = sl[b]; i < 576; i++) xr[i] = 0.f; break; }
            float sc = std::exp2(gain - mult * (float)(sfL_[ch][b] + G.preflag * kPretab[b]));
            for (int i = sl[b]; i < sl[b + 1]; i++) q(i, sc);
        }
    }
}

void Mp3Decoder::stereo(int gr) {
    if (hdr_.mode != 1) return;                         // só joint stereo
    const bool ms = hdr_.modeExt & 2;
    const bool is = hdr_.modeExt & 1;
    float* L = xr_[0];
    float* R = xr_[1];
    static const float kInvSqrt2 = 0.70710678118654752f;
    if (!is) {
        if (!ms) return;
        int n = std::max(nonzero_[0], nonzero_[1]);
        // linhas zeradas por huffman ainda podem ter valor após requantize? não: q(0)=0
        for (int i = 0; i < 576 && i < std::max(n, 576); i++) {
            float m = L[i], s = R[i];
            L[i] = (m + s) * kInvSqrt2;
            R[i] = (m - s) * kInvSqrt2;
        }
        return;
    }
    // Intensidade estéreo: marca, por linha, os fatores kl/kr (ou -1 = sem IS).
    float kl[576], kr[576];
    bool isLine[576];
    for (int i = 0; i < 576; i++) isLine[i] = false;
    const Granule& G = gr_[gr][1];
    const int* sl = kSfbLong[hdr_.srIndex];
    const int* ss = kSfbShort[hdr_.srIndex];
    auto factors = [&](int pos, float* a, float* b) {
        if (!hdr_.lsf) {
            if (pos == 6) { *a = 1.f; *b = 0.f; return; }
            double r = std::tan(pos * M_PI / 12.0);
            *a = (float)(r / (1.0 + r)); *b = (float)(1.0 / (1.0 + r));
        } else {
            double io = lsfIntensityScale_ ? 0.70710678118654752 : 0.84089641525371454;
            if (pos == 0) { *a = 1.f; *b = 1.f; }
            else if (pos & 1) { *a = (float)std::pow(io, (pos + 1) / 2); *b = 1.f; }
            else { *a = 1.f; *b = (float)std::pow(io, pos / 2); }
        }
    };
    auto doLong = [&](int fromSfb, int toSfb) {
        for (int b = fromSfb; b < toSfb; b++) {
            int sb = b == 21 ? 20 : b;
            int pos = sfL_[1][sb];
            int illegal = hdr_.lsf ? isIllegalL_[sb] : 7;
            if (pos == illegal && (hdr_.lsf || pos == 7)) continue;
            float a, c; factors(pos, &a, &c);
            for (int i = sl[b]; i < sl[b + 1]; i++) { isLine[i] = true; kl[i] = a; kr[i] = c; }
        }
    };
    if (G.winSwitch && G.blockType == 2) {
        const int sb0 = G.mixed ? 3 : 0;
        int base = G.mixed ? sl[hdr_.lsf ? 6 : 8] : 0;
        // linhas de cada (sfb, janela) no ordenamento decodificado
        int maxSfb[3] = {-1, -1, -1};
        {
            int line = base;
            for (int b = sb0; b < 13; b++) {
                int width = ss[b + 1] - ss[b];
                for (int w = 0; w < 3; w++) {
                    for (int i = 0; i < width; i++) if (ix_[1][line + i] != 0) maxSfb[w] = b;
                    line += width;
                }
            }
        }
        int line = base;
        for (int b = sb0; b < 13; b++) {
            int width = ss[b + 1] - ss[b];
            for (int w = 0; w < 3; w++) {
                if (b > maxSfb[w]) {
                    int sbx = b == 12 ? 11 : b;
                    int pos = sfS_[1][sbx][w];
                    int illegal = hdr_.lsf ? isIllegalS_[sbx] : 7;
                    if (pos != illegal) {
                        float a, c; factors(pos, &a, &c);
                        for (int i = 0; i < width; i++) { isLine[line + i] = true; kl[line + i] = a; kr[line + i] = c; }
                    }
                }
                line += width;
            }
        }
        if (G.mixed && maxSfb[0] < 0 && maxSfb[1] < 0 && maxSfb[2] < 0) {
            int longBands = hdr_.lsf ? 6 : 8, b0 = 0;
            while (b0 < longBands && sl[b0] < nonzero_[1]) b0++;
            if (nonzero_[1] > 0 && b0 > 0 && sl[b0 - 1] < nonzero_[1]) {}
            doLong(b0, longBands);
        }
    } else {
        int b0 = 0;
        while (b0 < 22 && sl[b0 + 1] <= nonzero_[1]) b0++;
        if (nonzero_[1] > 0 && b0 < 22 && sl[b0] < nonzero_[1]) b0++;
        doLong(b0, 22);
    }
    for (int i = 0; i < 576; i++) {
        if (isLine[i]) {
            float l = L[i];
            L[i] = l * kl[i];
            R[i] = l * kr[i];
        } else if (ms) {
            float m = L[i], s = R[i];
            L[i] = (m + s) * kInvSqrt2;
            R[i] = (m - s) * kInvSqrt2;
        }
    }
}

void Mp3Decoder::reorder(int gr, int ch) {
    const Granule& G = gr_[gr][ch];
    if (!(G.winSwitch && G.blockType == 2)) return;
    const int* ss = kSfbShort[hdr_.srIndex];
    float tmp[576];
    float* xr = xr_[ch];
    const int sb0 = G.mixed ? 3 : 0;
    for (int b = sb0; b < 13; b++) {
        int start = ss[b] * 3, width = ss[b + 1] - ss[b];
        for (int w = 0; w < 3; w++)
            for (int j = 0; j < width; j++)
                tmp[start + 3 * j + w] = xr[start + w * width + j];
        memcpy(xr + start, tmp + start, sizeof(float) * width * 3);
    }
}

void Mp3Decoder::antialias(int gr, int ch) {
    const Granule& G = gr_[gr][ch];
    if (G.winSwitch && G.blockType == 2 && !G.mixed) return;
    const Tables& t = T();
    const int sbLimit = (G.winSwitch && G.blockType == 2) ? 1 : 31;
    float* x = xr_[ch];
    for (int sb = 1; sb <= sbLimit; sb++) {
        for (int i = 0; i < 8; i++) {
            float lo = x[18 * sb - 1 - i], up = x[18 * sb + i];
            x[18 * sb - 1 - i] = lo * t.cs[i] - up * t.ca[i];
            x[18 * sb + i] = up * t.cs[i] + lo * t.ca[i];
        }
    }
}

void Mp3Decoder::hybrid(int gr, int ch) {
    const Tables& t = T();
    const Granule& G = gr_[gr][ch];
    float* x = xr_[ch];
    for (int sb = 0; sb < 32; sb++) {
        int bt = (G.winSwitch && G.mixed && sb < 2) ? 0 : G.blockType;
        float* in = x + sb * 18;
        float out[36];
        if (bt == 2) {
            for (int i = 0; i < 36; i++) out[i] = 0.f;
            for (int w = 0; w < 3; w++) {
                for (int i = 0; i < 12; i++) {
                    float s = 0.f;
                    for (int k = 0; k < 6; k++) s += in[3 * k + w] * t.cosShort[i][k];
                    out[6 + 6 * w + i] += s * t.winShort[i];
                }
            }
        } else {
            bool zero = true;
            for (int k = 0; k < 18; k++) if (in[k] != 0.f) { zero = false; break; }
            if (zero) { for (int i = 0; i < 36; i++) out[i] = 0.f; }
            else {
                for (int i = 0; i < 36; i++) {
                    float s = 0.f;
                    for (int k = 0; k < 18; k++) s += in[k] * t.cosLong[i][k];
                    out[i] = s * t.win[bt][i];
                }
            }
        }
        float* ov = overlap_[ch][sb];
        for (int i = 0; i < 18; i++) {
            in[i] = out[i] + ov[i];
            ov[i] = out[i + 18];
        }
        if (sb & 1) for (int i = 1; i < 18; i += 2) in[i] = -in[i];   // inversão de frequência
    }
}

void Mp3Decoder::synthesis(int ch, float* pcm, int stride) {
    const Tables& t = T();
    float* V = v_[ch];
    const float* x = xr_[ch];
    for (int ss = 0; ss < 18; ss++) {
        int off = vOff_[ch] = (vOff_[ch] - 64) & 1023;
        float S[32];
        for (int k = 0; k < 32; k++) S[k] = x[k * 18 + ss];
        for (int i = 0; i < 64; i++) {
            const float* n = t.synthN[i];
            float s = 0.f;
            for (int k = 0; k < 32; k++) s += n[k] * S[k];
            V[(off + i) & 1023] = s;
        }
        for (int j = 0; j < 32; j++) {
            float s = 0.f;
            for (int i = 0; i < 8; i++) {
                s += V[(off + i * 128 + j) & 1023] * kSynthWindow[i * 64 + j];
                s += V[(off + i * 128 + 96 + j) & 1023] * kSynthWindow[i * 64 + 32 + j];
            }
            pcm[(ss * 32 + j) * stride] = s;
        }
    }
}

} // namespace pm
