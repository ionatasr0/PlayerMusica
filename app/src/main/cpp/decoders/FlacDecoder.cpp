// PlayerMusica — decoder FLAC escrito do zero (especificação RFC 9639).
#include "FlacDecoder.h"
#include <algorithm>

namespace pm {

// ---------------------------------------------------------------- BitReader
void BitReader::reset(Source* src, int64_t pos) {
    src_ = src; src->seek(pos);
    srcPos_ = pos; bufLen_ = bufPos_ = 0; cache_ = 0; cacheBits_ = 0;
    eof_ = false; padBits_ = 0;
}

void BitReader::refill() {
    while (cacheBits_ <= 56) {
        if (bufPos_ >= bufLen_) {
            if (eof_) { cacheBits_ += 8; padBits_ += 8; continue; }  // completa com zeros
            int64_t r = src_->read(buf_, sizeof(buf_));
            if (r <= 0) { eof_ = true; continue; }
            bufLen_ = (int)r; bufPos_ = 0; srcPos_ += r;
        }
        cache_ |= (uint64_t)buf_[bufPos_++] << (56 - cacheBits_);
        cacheBits_ += 8;
    }
}

uint32_t BitReader::bits(int n) {
    if (n == 0) return 0;
    if (cacheBits_ < n) refill();
    uint32_t v = (uint32_t)(cache_ >> (64 - n));
    cache_ <<= n; cacheBits_ -= n;
    return v;
}

int32_t BitReader::sbits(int n) {
    if (n == 0) return 0;
    uint32_t v = bits(n);
    return (int32_t)(v << (32 - n)) >> (32 - n);
}

uint32_t BitReader::unary() {
    uint32_t count = 0;
    while (true) {
        if (cacheBits_ < 32) refill();
        if (cache_) {                    // bits abaixo de cacheBits_ são sempre zero
            int z = __builtin_clzll(cache_);
            cache_ <<= z + 1; cacheBits_ -= z + 1;
            return count + (uint32_t)z;
        }
        count += (uint32_t)cacheBits_;
        cache_ = 0; cacheBits_ = 0;
        if (overrun() || count > (1u << 30)) return count;  // dados corrompidos
    }
}

// ---------------------------------------------------------------- helpers
namespace {
uint8_t crc8(const uint8_t* p, int n) {
    uint8_t c = 0;
    while (n--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++) c = (uint8_t)((c & 0x80) ? (c << 1) ^ 0x07 : c << 1);
    }
    return c;
}
const int kRates[12] = {0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000};
const int kBps[8] = {0, 8, 12, -1, 16, 20, 24, 32};
} // namespace

// ---------------------------------------------------------------- open
bool FlacDecoder::open(Source* src, std::string* error) {
    src_ = src;
    src->seek(0);
    uint8_t hdr[10];
    if (!src->readFully(hdr, 4)) { *error = "arquivo vazio"; return false; }
    if (memcmp(hdr, "ID3", 3) == 0) {                     // ID3v2 antes do fLaC (comum)
        src->readFully(hdr + 4, 6);
        int64_t sz = (hdr[6] & 0x7f) << 21 | (hdr[7] & 0x7f) << 14 | (hdr[8] & 0x7f) << 7 | (hdr[9] & 0x7f);
        src->seek(10 + sz + ((hdr[5] & 0x10) ? 10 : 0));
        if (!src->readFully(hdr, 4)) { *error = "FLAC truncado"; return false; }
    }
    if (memcmp(hdr, "fLaC", 4) != 0) { *error = "assinatura fLaC ausente"; return false; }

    bool haveInfo = false, last = false;
    while (!last) {
        uint8_t bh[4];
        if (!src->readFully(bh, 4)) { *error = "metadados truncados"; return false; }
        last = bh[0] & 0x80;
        int type = bh[0] & 0x7f;
        int len = bh[1] << 16 | bh[2] << 8 | bh[3];
        int64_t next = src->tell() + len;
        if (type == 0 && len >= 34) {                      // STREAMINFO
            uint8_t si[34];
            src->readFully(si, 34);
            minBlock_ = si[0] << 8 | si[1];
            maxBlock_ = si[2] << 8 | si[3];
            info_.sampleRate = si[10] << 12 | si[11] << 4 | si[12] >> 4;
            info_.channels = ((si[12] >> 1) & 7) + 1;
            streamBps_ = ((si[12] & 1) << 4 | si[13] >> 4) + 1;
            int64_t total = (int64_t)(si[13] & 0xf) << 32 | (uint32_t)(si[14] << 24 | si[15] << 16 | si[16] << 8 | si[17]);
            info_.totalFrames = total > 0 ? total : -1;
            haveInfo = true;
        }
        src->seek(next);
    }
    if (!haveInfo || info_.sampleRate == 0) { *error = "STREAMINFO ausente"; return false; }
    if (maxBlock_ == 0) maxBlock_ = 65535;
    firstFrameOffset_ = src->tell();
    info_.bitsPerSample = streamBps_;
    info_.codec = "FLAC";
    if (info_.totalFrames > 0 && src->size() > 0)
        info_.bitrateKbps = (int)((src->size() - firstFrameOffset_) * 8 * info_.sampleRate / info_.totalFrames / 1000);
    for (int c = 0; c < 8; c++) ch_[c].assign(65536, 0);
    br_.reset(src, firstFrameOffset_);
    return true;
}

// ---------------------------------------------------------------- headers / sync
bool FlacDecoder::parseHeaderAt(int64_t pos, FrameHeader* h, int* headerLen) {
    uint8_t b[16];
    src_->seek(pos);
    int64_t n = src_->read(b, 16);
    if (n < 6 || b[0] != 0xFF || (b[1] & 0xFE) != 0xF8) return false;
    bool variable = b[1] & 1;
    int bsCode = b[2] >> 4, srCode = b[2] & 15;
    int chMode = b[3] >> 4, bpsCode = (b[3] >> 1) & 7;
    if (bsCode == 0 || srCode == 15 || chMode > 10 || bpsCode == 3 || (b[3] & 1)) return false;
    int i = 4;
    // número em "UTF-8" estendido (até 7 bytes)
    uint64_t num = b[i];
    int extra = 0;
    if (!(num & 0x80)) extra = 0;
    else if ((num & 0xE0) == 0xC0) { extra = 1; num &= 0x1F; }
    else if ((num & 0xF0) == 0xE0) { extra = 2; num &= 0x0F; }
    else if ((num & 0xF8) == 0xF0) { extra = 3; num &= 0x07; }
    else if ((num & 0xFC) == 0xF8) { extra = 4; num &= 0x03; }
    else if ((num & 0xFE) == 0xFC) { extra = 5; num &= 0x01; }
    else if (num == 0xFE) { extra = 6; num = 0; }
    else return false;
    i++;
    if (i + extra + 3 > n) return false;
    for (int k = 0; k < extra; k++, i++) {
        if ((b[i] & 0xC0) != 0x80) return false;
        num = num << 6 | (b[i] & 0x3F);
    }
    int bs;
    if (bsCode == 1) bs = 192;
    else if (bsCode <= 5) bs = 576 << (bsCode - 2);
    else if (bsCode == 6) bs = b[i++] + 1;
    else if (bsCode == 7) { bs = (b[i] << 8 | b[i + 1]) + 1; i += 2; }
    else bs = 256 << (bsCode - 8);
    int sr;
    if (srCode == 0) sr = info_.sampleRate;
    else if (srCode < 12) sr = kRates[srCode];
    else if (srCode == 12) sr = b[i++] * 1000;
    else if (srCode == 13) { sr = b[i] << 8 | b[i + 1]; i += 2; }
    else { sr = (b[i] << 8 | b[i + 1]) * 10; i += 2; }
    if (i >= n || crc8(b, i) != b[i]) return false;
    h->blockSize = bs;
    h->sampleRate = sr;
    h->channelMode = chMode;
    h->bps = bpsCode == 0 ? streamBps_ : kBps[bpsCode];
    h->firstSample = variable ? (int64_t)num : (int64_t)num * (minBlock_ == maxBlock_ ? maxBlock_ : (minBlock_ ? minBlock_ : bs));
    *headerLen = i + 1;
    int nch = chMode < 8 ? chMode + 1 : 2;
    return nch == info_.channels && sr == info_.sampleRate;
}

bool FlacDecoder::findFrame(int64_t from, int64_t limit, int64_t* pos, FrameHeader* h) {
    uint8_t buf[4096];
    int64_t p = from;
    while (p < limit) {
        src_->seek(p);
        int64_t n = src_->read(buf, sizeof(buf));
        if (n < 2) return false;
        for (int i = 0; i + 1 < n; i++) {
            if (buf[i] == 0xFF && (buf[i + 1] & 0xFE) == 0xF8) {
                int hl;
                if (parseHeaderAt(p + i, h, &hl)) { *pos = p + i; return true; }
            }
        }
        p += n - 1;
    }
    return false;
}

// ---------------------------------------------------------------- decode
bool FlacDecoder::decodeResidual(int32_t* dst, int order, int blockSize) {
    int method = (int)br_.bits(2);
    if (method > 1) return false;
    int paramBits = method == 0 ? 4 : 5, escape = method == 0 ? 15 : 31;
    int partOrder = (int)br_.bits(4);
    int parts = 1 << partOrder;
    int perPart = blockSize >> partOrder;
    if (perPart < order) return false;
    int idx = order;
    for (int p = 0; p < parts; p++) {
        int k = (int)br_.bits(paramBits);
        int n = (p == 0) ? perPart - order : perPart;
        if (k == escape) {
            int nb = (int)br_.bits(5);
            for (int j = 0; j < n; j++) dst[idx++] = br_.sbits(nb);
        } else {
            for (int j = 0; j < n; j++) {
                uint32_t q = br_.unary();
                uint32_t u = (q << k) | br_.bits(k);
                dst[idx++] = (int32_t)(u >> 1) ^ -(int32_t)(u & 1);
            }
        }
        if (br_.overrun()) return false;
    }
    return true;
}

bool FlacDecoder::decodeSubframe(int c, int bps, int bs) {
    int32_t* s = ch_[c].data();
    if (br_.bits(1)) return false;                       // bit de padding
    int type = (int)br_.bits(6);
    int wasted = 0;
    if (br_.bits(1)) wasted = (int)br_.unary() + 1;
    bps -= wasted;
    if (bps <= 0 || bps > 33) return false;
    if (type == 0) {                                     // CONSTANT
        int32_t v = br_.sbits(bps);
        std::fill(s, s + bs, v);
    } else if (type == 1) {                              // VERBATIM
        for (int i = 0; i < bs; i++) s[i] = br_.sbits(bps);
    } else if (type >= 8 && type <= 12) {                // FIXED
        int order = type - 8;
        for (int i = 0; i < order; i++) s[i] = br_.sbits(bps);
        if (!decodeResidual(s, order, bs)) return false;
        switch (order) {
            case 1: for (int i = 1; i < bs; i++) s[i] += s[i - 1]; break;
            case 2: for (int i = 2; i < bs; i++) s[i] += 2 * s[i - 1] - s[i - 2]; break;
            case 3: for (int i = 3; i < bs; i++) s[i] += 3 * s[i - 1] - 3 * s[i - 2] + s[i - 3]; break;
            case 4: for (int i = 4; i < bs; i++) s[i] += 4 * s[i - 1] - 6 * s[i - 2] + 4 * s[i - 3] - s[i - 4]; break;
            default: break;
        }
    } else if (type >= 32) {                             // LPC
        int order = type - 31;
        for (int i = 0; i < order; i++) s[i] = br_.sbits(bps);
        int prec = (int)br_.bits(4) + 1;
        if (prec == 16) return false;
        int shift = br_.sbits(5);
        if (shift < 0) return false;
        int32_t coef[32];
        for (int i = 0; i < order; i++) coef[i] = br_.sbits(prec);
        if (!decodeResidual(s, order, bs)) return false;
        for (int i = order; i < bs; i++) {
            int64_t sum = 0;
            const int32_t* h = s + i - 1;
            for (int j = 0; j < order; j++) sum += (int64_t)coef[j] * h[-j];
            s[i] += (int32_t)(sum >> shift);
        }
    } else {
        return false;
    }
    if (wasted) for (int i = 0; i < bs; i++) s[i] = (int32_t)((uint32_t)s[i] << wasted);
    return !br_.overrun();
}

bool FlacDecoder::decodeFrame() {
    // Procura o próximo cabeçalho válido a partir da posição atual.
    int64_t pos = br_.bytePos();
    FrameHeader h{};
    int hl;
    if (!parseHeaderAt(pos, &h, &hl)) {
        int64_t limit = src_->size() > 0 ? src_->size() : INT64_MAX;
        if (!findFrame(pos + 1, limit, &pos, &h)) return false;
        parseHeaderAt(pos, &h, &hl);
    }
    br_.reset(src_, pos + hl);
    const int nch = h.channelMode < 8 ? h.channelMode + 1 : 2;
    const int bs = h.blockSize;
    for (int c = 0; c < nch; c++) {
        int bps = h.bps;
        if ((h.channelMode == 8 && c == 1) || (h.channelMode == 9 && c == 0) || (h.channelMode == 10 && c == 1)) bps++;
        if (!decodeSubframe(c, bps, bs)) {
            // frame corrompido: pula para o próximo sync
            br_.reset(src_, pos + 2);
            pcmFrames_ = 0;
            return !br_.eof();
        }
    }
    br_.alignByte();
    br_.bits(16);                                        // CRC-16 do frame
    int32_t* a = ch_[0].data();
    int32_t* b = ch_[1].data();
    switch (h.channelMode) {
        case 8: for (int i = 0; i < bs; i++) b[i] = a[i] - b[i]; break;                     // left/side
        case 9: for (int i = 0; i < bs; i++) a[i] += b[i]; break;                           // side/right
        case 10:
            for (int i = 0; i < bs; i++) {                                                  // mid/side
                int64_t mid = ((int64_t)a[i] << 1) | (b[i] & 1);
                int64_t side = b[i];
                a[i] = (int32_t)((mid + side) >> 1);
                b[i] = (int32_t)((mid - side) >> 1);
            }
            break;
        default: break;
    }
    pcm_.resize((size_t)bs * nch);
    const float scale = 1.0f / (float)(1u << (h.bps - 1 > 30 ? 30 : h.bps - 1)) / (h.bps > 31 ? 2.f : 1.f);
    for (int c = 0; c < nch; c++) {
        const int32_t* s = ch_[c].data();
        float* o = pcm_.data() + c;
        for (int i = 0; i < bs; i++, o += nch) *o = (float)s[i] * scale;
    }
    pcmFrames_ = bs; pcmPos_ = 0;
    pcmFirstSample_ = h.firstSample;
    return true;
}

int FlacDecoder::read(float* out, int maxFrames) {
    const int nch = info_.channels;
    int done = 0;
    while (done < maxFrames) {
        if (pcmPos_ >= pcmFrames_) {
            if (ended_) break;
            if (!decodeFrame()) { ended_ = true; break; }
            if (discard_ > 0) {
                int d = (int)std::min<int64_t>(discard_, pcmFrames_);
                pcmPos_ = d; discard_ -= d;
            }
            continue;
        }
        int n = std::min(pcmFrames_ - pcmPos_, maxFrames - done);
        memcpy(out + (size_t)done * nch, pcm_.data() + (size_t)pcmPos_ * nch, sizeof(float) * n * nch);
        pcmPos_ += n; done += n;
    }
    return done;
}

bool FlacDecoder::seek(int64_t target) {
    if (target < 0) target = 0;
    ended_ = false;
    pcmFrames_ = pcmPos_ = 0;
    int64_t lo = firstFrameOffset_, hi = src_->size() > 0 ? src_->size() : firstFrameOffset_;
    int64_t best = firstFrameOffset_;
    int64_t bestSample = 0;
    // Busca binária por byte: encontra o último frame que começa em ou antes do alvo.
    for (int iter = 0; iter < 40 && hi - lo > 8192; iter++) {
        int64_t mid = lo + (hi - lo) / 2;
        int64_t pos; FrameHeader h{};
        if (!findFrame(mid, hi, &pos, &h)) { hi = mid; continue; }
        if (h.firstSample <= target) {
            best = pos; bestSample = h.firstSample; lo = pos + 1;
            if (target < h.firstSample + h.blockSize) break;
        } else {
            hi = mid;
        }
    }
    br_.reset(src_, best);
    discard_ = target - bestSample;
    // Avança frames inteiros sem converter quando o alvo está longe.
    return true;
}

} // namespace pm
