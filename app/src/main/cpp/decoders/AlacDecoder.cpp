// PlayerMusica — Apple Lossless (ALAC). Formato aberto pela Apple (Apache 2.0);
// lógica conferida com o decodificador do FFmpeg (libavcodec/alac.c).
// Cada pacote: elementos SCE/CPE/LFE com Golomb-Rice adaptativo, LPC adaptativo
// e descorrelação estéreo ponderada.
#include "AlacDecoder.h"
#include <algorithm>
#include <cstring>

namespace pm {

namespace {
const uint8_t kOffsets[8][8] = {
    {0}, {0, 1}, {2, 0, 1}, {2, 0, 1, 3}, {2, 0, 1, 3, 4}, {2, 0, 1, 4, 5, 3}, {2, 0, 1, 4, 5, 6, 3}, {2, 6, 7, 0, 1, 4, 5, 3}};
inline uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
inline int ilog2(uint32_t v) { return v ? 31 - __builtin_clz(v) : 0; }
inline int32_t signExtend(uint32_t v, int bits) { return bits >= 32 ? (int32_t)v : (int32_t)(v << (32 - bits)) >> (32 - bits); }
inline int signOnly(int v) { return (v > 0) - (v < 0); }
} // namespace

bool AlacDecoder::open(Source* src, std::string* error) {
    src_ = src;
    if (!mp4_.open(src, error)) return false;
    const auto& c = mp4_.config;
    if (mp4_.codec != 0x616c6163 /* alac */ || c.size() < 24) { *error = "ALAC: configuração ausente"; return false; }
    maxFrame_ = be32(&c[0]);
    sampleSize_ = c[5];
    historyMult_ = c[6];
    initialHistory_ = c[7];
    riceLimit_ = c[8];
    nch_ = c[9];
    int rate = (int)be32(&c[20]);
    if (rate <= 0) rate = mp4_.sampleRate;
    if (!maxFrame_ || maxFrame_ > 4096 * 4096 || nch_ < 1 || nch_ > kMaxCh ||
        (sampleSize_ != 16 && sampleSize_ != 20 && sampleSize_ != 24 && sampleSize_ != 32) || rate <= 0 ||
        riceLimit_ > 25 /* o leitor de bits espia no máximo 25 */) {
        *error = "ALAC: configuração inválida";
        return false;
    }
    for (int ch = 0; ch < nch_; ch++) buf_[ch].resize(maxFrame_);
    for (int ch = 0; ch < 2; ch++) { err_[ch].resize(maxFrame_); extra_[ch].resize(maxFrame_); }
    pcm_.resize((size_t)maxFrame_ * nch_);
    info_.sampleRate = rate;
    info_.channels = nch_;
    info_.bitsPerSample = sampleSize_;
    info_.codec = "ALAC";
    info_.bitrateKbps = (int)(mp4_.bitrate() / 1000);
    packets_ = std::move(mp4_.samples);
    timeScale_ = mp4_.timescale ? (double)rate / mp4_.timescale : 1.0;
    skip_ = (int64_t)(mp4_.editSkip * timeScale_ + 0.5);
    int64_t total = mp4_.editLength >= 0 ? (int64_t)(mp4_.editLength * timeScale_ + 0.5)
                                         : (int64_t)(mp4_.mediaDuration * timeScale_ + 0.5) - skip_;
    end_ = skip_ + std::max<int64_t>(0, total);
    info_.totalFrames = end_ - skip_;
    pos_ = skip_;
    next_ = 0;
    pcmLen_ = 0;
    return true;
}

uint32_t AlacDecoder::decodeScalar(int k, int bps) {
    uint32_t x = 0;
    while (x < 9 && gb_.get1()) x++;
    if (x > 8) return gb_.get(bps);
    if (k != 1) {
        uint32_t extra = k ? gb_.peek(k) : 0;
        x = (x << k) - x;
        if (extra > 1) { x += extra - 1; gb_.skip(k); }
        else if (k) gb_.skip(k - 1);
    }
    return x;
}

bool AlacDecoder::riceDecompress(int32_t* out, int n, int bps, int historyMult) {
    uint32_t history = (uint32_t)initialHistory_;
    uint32_t signMod = 0;
    for (int i = 0; i < n; i++) {
        if (gb_.overrun()) return false;
        int k = std::min(ilog2((history >> 9) + 3), riceLimit_);
        uint32_t x = decodeScalar(k, bps) + signMod;
        signMod = 0;
        out[i] = (int32_t)((x >> 1) ^ (0u - (x & 1)));
        if (x > 0xffff) history = 0xffff;
        else history += x * historyMult - ((history * historyMult) >> 9);
        if (history < 128 && i + 1 < n) {
            k = std::min(7 - ilog2(history) + (int)((history + 16) >> 6), riceLimit_);
            int block = (int)decodeScalar(k, 16);
            if (block > 0) {
                if (block >= n - i) block = n - i - 1;
                memset(out + i + 1, 0, sizeof(int32_t) * block);
                i += block;
            }
            if (block <= 0xffff) signMod = 1;
            history = 0;
        }
    }
    return true;
}

static void lpcPrediction(const int32_t* err, int32_t* outS, int n, int bps, int16_t* coefs, int order, int quant) {
    uint32_t* out = (uint32_t*)outS;
    out[0] = (uint32_t)err[0];
    if (n <= 1) return;
    if (!order) { for (int i = 1; i < n; i++) out[i] = (uint32_t)err[i]; return; }
    if (order == 31) {
        for (int i = 1; i < n; i++) out[i] = (uint32_t)signExtend(out[i - 1] + (uint32_t)err[i], bps);
        return;
    }
    int i = 1;
    for (; i <= order && i < n; i++) out[i] = (uint32_t)signExtend(out[i - 1] + (uint32_t)err[i], bps);
    for (; i < n; i++) {
        const uint32_t* pred = out + i - order;           // pred[0..order-1] depois de d
        const int d = (int)out[i - order - 1];
        uint32_t val = 0;
        for (int j = 0; j < order; j++) val += (pred[j] - (uint32_t)d) * (uint32_t)(int32_t)coefs[j];
        int32_t v = (int32_t)(((int64_t)(int32_t)val + (1LL << (quant - 1))) >> quant);
        uint32_t errVal = (uint32_t)err[i];
        out[i] = (uint32_t)signExtend((uint32_t)v + (uint32_t)d + errVal, bps);
        int es = signOnly((int32_t)errVal);
        if (es) {
            for (int j = 0; j < order && (int32_t)(errVal * (uint32_t)es) > 0; j++) {
                int32_t dv = (int32_t)((uint32_t)d - pred[j]);
                int sign = signOnly(dv) * es;
                coefs[j] = (int16_t)(coefs[j] - sign);
                uint32_t sv = (uint32_t)dv * (uint32_t)sign;
                errVal -= (uint32_t)((int32_t)sv >> quant) * (uint32_t)(j + 1);
            }
        }
    }
}

int AlacDecoder::decodeElement(int chIndex, int channels) {
    gb_.skip(4 + 12);
    int hasSize = gb_.get1();
    int extraBits = (int)gb_.get(2) << 3;
    int bps = sampleSize_ - extraBits + channels - 1;
    if (bps > 32 || bps < 1) return -1;
    int compressed = !gb_.get1();
    uint32_t outSamples = hasSize ? gb_.get(32) : maxFrame_;
    if (!outSamples || outSamples > maxFrame_) return -1;
    if (nbSamples_ && (int)outSamples != nbSamples_) return -1;
    nbSamples_ = (int)outSamples;
    const int n = nbSamples_;
    int32_t* outb[2] = {buf_[chIndex].data(), channels == 2 ? buf_[chIndex + 1].data() : nullptr};
    int decorrShift = 0, decorrWeight = 0;

    if (compressed) {
        int16_t coefs[2][32];
        int order[2], predType[2], quant[2], mult[2];
        if (!riceLimit_) return -1;
        decorrShift = (int)gb_.get(8);
        decorrWeight = (int)gb_.get(8);
        if (channels == 2 && decorrWeight && decorrShift > 31) return -1;
        for (int ch = 0; ch < channels; ch++) {
            predType[ch] = (int)gb_.get(4);
            quant[ch] = (int)gb_.get(4);
            mult[ch] = (int)gb_.get(3);
            order[ch] = (int)gb_.get(5);
            if (order[ch] >= (int)maxFrame_ || !quant[ch]) return -1;
            for (int i = order[ch] - 1; i >= 0; i--) coefs[ch][i] = (int16_t)gb_.get(16);
        }
        if (extraBits) {
            if ((int64_t)gb_.bitsLeft() < (int64_t)n * channels * extraBits) return -1;
            for (int i = 0; i < n; i++)
                for (int ch = 0; ch < channels; ch++) extra_[ch][i] = (int32_t)gb_.get(extraBits);
        }
        for (int ch = 0; ch < channels; ch++) {
            if (!riceDecompress(err_[ch].data(), n, bps, mult[ch] * historyMult_ / 4)) return -1;
            if (predType[ch] == 15) lpcPrediction(err_[ch].data(), err_[ch].data(), n, bps, nullptr, 31, 0);
            lpcPrediction(err_[ch].data(), outb[ch], n, bps, coefs[ch], order[ch], quant[ch]);
        }
    } else {
        if ((int64_t)gb_.bitsLeft() < (int64_t)n * channels * sampleSize_) return -1;
        for (int i = 0; i < n; i++)
            for (int ch = 0; ch < channels; ch++) outb[ch][i] = signExtend(gb_.get(sampleSize_), sampleSize_);
        extraBits = 0;
    }

    if (channels == 2 && decorrWeight) {
        for (int i = 0; i < n; i++) {
            uint32_t a = (uint32_t)outb[0][i], b = (uint32_t)outb[1][i];
            a -= (uint32_t)((int32_t)(b * (uint32_t)decorrWeight) >> decorrShift);
            b += a;
            outb[0][i] = (int32_t)b;
            outb[1][i] = (int32_t)a;
        }
    }
    if (extraBits)
        for (int ch = 0; ch < channels; ch++)
            for (int i = 0; i < n; i++) outb[ch][i] = (int32_t)(((uint32_t)outb[ch][i] << extraBits) | (uint32_t)extra_[ch][i]);
    return 0;
}

bool AlacDecoder::decodePacket(size_t idx) {
    const auto& p = packets_[idx];
    pcmStart_ = (int64_t)(mp4_.sampleTime(idx) * timeScale_ + 0.5);
    int64_t nextT = idx + 1 < packets_.size() ? (int64_t)(mp4_.sampleTime(idx + 1) * timeScale_ + 0.5) : end_;
    int expected = (int)std::max<int64_t>(0, std::min<int64_t>(nextT - pcmStart_, maxFrame_));
    pkt_.resize(p.size + 8);
    src_->seek(p.offset);
    bool ok = src_->readFully(pkt_.data(), p.size);
    memset(pkt_.data() + p.size, 0, 8);
    gb_.reset(pkt_.data(), p.size);
    nbSamples_ = 0;
    int ch = 0;
    bool gotEnd = false;
    while (ok && gb_.bitsLeft() >= 3) {
        int el = (int)gb_.get(3);
        if (el == 7) { gotEnd = true; break; }        // END
        if (el > 1 && el != 3) { ok = false; break; } // só SCE, CPE e LFE
        int channels = el == 1 ? 2 : 1;
        if (ch + channels > nch_ || decodeElement(ch, channels) < 0) { ok = false; break; }
        ch += channels;
    }
    if (!ok || !gotEnd || ch != nch_ || nbSamples_ <= 0) {
        // pacote ruim: silêncio com a duração esperada
        pcmLen_ = expected;
        std::fill(pcm_.begin(), pcm_.begin() + (size_t)pcmLen_ * nch_, 0.0f);
        return true;
    }
    pcmLen_ = nbSamples_;
    const float scale = sampleSize_ == 32 ? 0.0f : 1.0f / (float)(1u << (sampleSize_ - 1));
    const uint8_t* map = kOffsets[nch_ - 1];
    for (int c = 0; c < nch_; c++) {
        const int32_t* s = buf_[c].data();
        float* o = pcm_.data() + map[c];
        if (sampleSize_ == 32)
            for (int i = 0; i < pcmLen_; i++) o[(size_t)i * nch_] = (float)s[i] * (1.0f / 2147483648.0f);
        else
            for (int i = 0; i < pcmLen_; i++) o[(size_t)i * nch_] = (float)signExtend((uint32_t)s[i], sampleSize_) * scale;
    }
    return true;
}

int AlacDecoder::read(float* out, int maxFrames) {
    int done = 0;
    while (done < maxFrames && pos_ < end_) {
        int64_t off = pos_ - pcmStart_;
        if (pcmLen_ > 0 && off >= 0 && off < pcmLen_) {
            int n = (int)std::min<int64_t>({(int64_t)pcmLen_ - off, (int64_t)(maxFrames - done), end_ - pos_});
            memcpy(out + (size_t)done * nch_, pcm_.data() + off * nch_, sizeof(float) * n * nch_);
            done += n;
            pos_ += n;
            continue;
        }
        if (next_ >= packets_.size()) break;
        decodePacket(next_++);
        if (pcmLen_ > 0 && pos_ < pcmStart_) pos_ = std::min(pcmStart_, end_);   // buraco na linha do tempo
    }
    return done;
}

bool AlacDecoder::seek(int64_t frame) {
    int64_t target = skip_ + std::max<int64_t>(0, frame);
    if (target > end_) target = end_;
    size_t p = mp4_.sampleAt((int64_t)(target / timeScale_));
    if (p >= packets_.size()) p = packets_.empty() ? 0 : packets_.size() - 1;
    next_ = p;
    pcmLen_ = 0;
    pos_ = target;
    return true;
}

} // namespace pm
