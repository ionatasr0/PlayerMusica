// PlayerMusica — decoder WAV escrito do zero.
#include "WavDecoder.h"
#include <cmath>

namespace pm {

namespace {
float alaw(uint8_t v) {
    v ^= 0x55;
    int seg = (v >> 4) & 7, mant = v & 15;
    int s = seg == 0 ? (mant << 4) + 8 : ((mant << 4) + 0x108) << (seg - 1);
    return (float)((v & 0x80) ? s : -s) / 32768.f;
}
float mulaw(uint8_t v) {
    v = ~v;
    int seg = (v >> 4) & 7, mant = v & 15;
    int s = (((mant << 3) + 0x84) << seg) - 0x84;
    return (float)((v & 0x80) ? -s : s) / 32768.f;
}
} // namespace

bool WavDecoder::open(Source* src, std::string* error) {
    src_ = src;
    src->seek(0);
    char id[4];
    if (!src->readFully(id, 4)) { *error = "arquivo vazio"; return false; }
    bool rf64 = memcmp(id, "RF64", 4) == 0;
    if (!rf64 && memcmp(id, "RIFF", 4) != 0) { *error = "não é RIFF"; return false; }
    src->readLE32();
    if (!src->readFully(id, 4) || memcmp(id, "WAVE", 4) != 0) { *error = "não é WAVE"; return false; }

    bool haveFmt = false;
    int64_t ds64DataSize = -1;
    int fmtTag = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    while (true) {
        bool ok;
        if (!src->readFully(id, 4)) break;
        uint32_t len = src->readLE32(&ok);
        if (!ok) break;
        int64_t next = src->tell() + len + (len & 1);
        if (memcmp(id, "ds64", 4) == 0 && len >= 24) {
            src->readLE32(); src->readLE32();            // riff size
            uint64_t lo = src->readLE32(), hi = src->readLE32();
            ds64DataSize = (int64_t)(hi << 32 | lo);
        } else if (memcmp(id, "fmt ", 4) == 0 && len >= 16) {
            fmtTag = src->readLE16();
            channels = src->readLE16();
            rate = src->readLE32();
            src->readLE32();                              // byte rate
            blockAlign_ = src->readLE16();
            bits = src->readLE16();
            if (fmtTag == 0xFFFE && len >= 40) {          // WAVE_FORMAT_EXTENSIBLE
                src->readLE16(); src->readLE16(); src->readLE32();
                fmtTag = src->readLE16();                 // 2 primeiros bytes do GUID
            }
            haveFmt = true;
        } else if (memcmp(id, "data", 4) == 0) {
            if (!haveFmt) { *error = "chunk data antes do fmt"; return false; }
            dataStart_ = src->tell();
            dataSize_ = (len == 0xFFFFFFFFu && ds64DataSize >= 0) ? ds64DataSize : len;
            if (src->size() > 0 && dataStart_ + dataSize_ > src->size())
                dataSize_ = src->size() - dataStart_;     // arquivo truncado
            break;
        }
        if (!src->seek(next)) break;
    }
    if (!haveFmt || dataStart_ == 0) { *error = "WAV sem fmt/data"; return false; }
    if (channels < 1 || channels > 8 || rate < 1000 || rate > 768000) { *error = "WAV com parâmetros inválidos"; return false; }

    switch (fmtTag) {
        case 1: kind_ = Pcm; break;
        case 3: kind_ = Float; break;
        case 6: kind_ = ALaw; bits = 8; break;
        case 7: kind_ = MuLaw; bits = 8; break;
        default: *error = "codec WAV não suportado (tag " + std::to_string(fmtTag) + ")"; return false;
    }
    bytesPerSample_ = (bits + 7) / 8;
    if (kind_ == Pcm && (bytesPerSample_ < 1 || bytesPerSample_ > 4)) { *error = "bits por amostra inválido"; return false; }
    if (kind_ == Float && bytesPerSample_ != 4 && bytesPerSample_ != 8) { *error = "float WAV inválido"; return false; }
    if (blockAlign_ < bytesPerSample_ * channels) blockAlign_ = bytesPerSample_ * channels;

    info_.sampleRate = (int)rate;
    info_.channels = channels;
    info_.bitsPerSample = bits;
    info_.totalFrames = dataSize_ / blockAlign_;
    info_.bitrateKbps = (int)((int64_t)rate * blockAlign_ * 8 / 1000);
    info_.codec = kind_ == Float ? "WAV float" : "WAV";
    framePos_ = 0;
    src->seek(dataStart_);
    return true;
}

int WavDecoder::read(float* out, int maxFrames) {
    int64_t left = info_.totalFrames - framePos_;
    int n = (int)std::min<int64_t>(left, maxFrames);
    if (n <= 0) return 0;
    raw_.resize((size_t)n * blockAlign_);
    int64_t got = src_->read(raw_.data(), (int64_t)n * blockAlign_);
    n = (int)(got / blockAlign_);
    const int ch = info_.channels, bps = bytesPerSample_;
    for (int f = 0; f < n; f++) {
        const uint8_t* p = raw_.data() + (size_t)f * blockAlign_;
        for (int c = 0; c < ch; c++, p += bps) {
            float v;
            switch (kind_) {
                case Pcm:
                    switch (bps) {
                        case 1: v = ((int)p[0] - 128) / 128.f; break;
                        case 2: v = (int16_t)(p[0] | p[1] << 8) / 32768.f; break;
                        case 3: v = (float)((int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) >> 8) / 8388608.f; break;
                        default: v = (float)((double)(int32_t)((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24) / 2147483648.0); break;
                    }
                    break;
                case Float:
                    if (bps == 4) { float f32; memcpy(&f32, p, 4); v = f32; }
                    else { double f64; memcpy(&f64, p, 8); v = (float)f64; }
                    if (!std::isfinite(v)) v = 0;
                    break;
                case ALaw: v = alaw(p[0]); break;
                default: v = mulaw(p[0]); break;
            }
            *out++ = v;
        }
    }
    framePos_ += n;
    return n;
}

bool WavDecoder::seek(int64_t frame) {
    if (frame < 0) frame = 0;
    if (frame > info_.totalFrames) frame = info_.totalFrames;
    framePos_ = frame;
    return src_->seek(dataStart_ + frame * blockAlign_);
}

} // namespace pm
