#include "Mp4Demuxer.h"
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace pm {

static constexpr uint32_t fourcc(const char* s) {
    return (uint32_t)(uint8_t)s[0] << 24 | (uint32_t)(uint8_t)s[1] << 16 | (uint32_t)(uint8_t)s[2] << 8 | (uint8_t)s[3];
}

static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t be64(const uint8_t* p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
static uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }

bool Mp4Demuxer::open(Source* src, std::string* error) {
    src_ = src;
    int64_t size = src->size();
    if (!parseBoxes(0, size, 0) || !haveAudio_) {
        *error = "M4A sem faixa de áudio";
        return false;
    }
    Track& t = t_;
    codec = t.codec; objectType = t.objectType; config = t.config;
    channels = t.channels; sampleRate = t.rate; sampleSize = t.bits; timescale = t.timescale;

    // tabela de amostras: stsc + stco + stsz
    uint32_t n = t.fixedSize ? t.count : (uint32_t)t.sizes.size();
    if (n == 0 || t.chunkOffsets.empty() || t.stsc.empty()) { *error = "M4A sem amostras"; return false; }
    samples.reserve(n);
    size_t si = 0;
    for (size_t e = 0; e < t.stsc.size() && si < n; e++) {
        uint32_t firstChunk = t.stsc[e].firstChunk;
        uint32_t lastChunk = e + 1 < t.stsc.size() ? t.stsc[e + 1].firstChunk : (uint32_t)t.chunkOffsets.size() + 1;
        for (uint32_t c = firstChunk; c < lastChunk && si < n; c++) {
            if (c == 0 || c > t.chunkOffsets.size()) break;
            int64_t off = t.chunkOffsets[c - 1];
            for (uint32_t k = 0; k < t.stsc[e].perChunk && si < n; k++, si++) {
                uint32_t sz = t.fixedSize ? t.fixedSize : t.sizes[si];
                samples.push_back({off, sz});
                off += sz;
            }
        }
    }
    if (samples.empty()) { *error = "M4A sem amostras"; return false; }

    int64_t s = 0, time = 0;
    for (auto& r : t.stts) {
        stts_.push_back({r.first, r.second, s, time});
        s += r.first; time += (int64_t)r.first * r.second;
    }
    if (stts_.empty()) { *error = "M4A sem stts"; return false; }
    mediaDuration = time;

    if (t.editMediaTime >= 0) {
        editSkip = t.editMediaTime;
        if (t.editDuration > 0 && movieTimescale_ > 0 && t.timescale > 0) {
            // Arredonda para a amostra mais próxima em vez de truncar a edição.
            const int64_t half = movieTimescale_ / 2;
            if (t.editDuration > (INT64_MAX - half) / t.timescale) {
                *error = "Duração da edição M4A inválida";
                return false;
            }
            editLength = (t.editDuration * (int64_t)t.timescale + half) / movieTimescale_;
        }
    } else if (smpbSkip_ >= 0) {
        editSkip = smpbSkip_;
        editLength = smpbLength_ > 0 ? smpbLength_ : -1;
    }
    if (editLength >= 0 && editLength > mediaDuration - editSkip) editLength = std::max<int64_t>(0, mediaDuration - editSkip);
    return true;
}

int64_t Mp4Demuxer::sampleTime(size_t i) const {
    for (auto& r : stts_)
        if ((int64_t)i < r.firstSample + r.count) return r.firstTime + (int64_t)(i - r.firstSample) * r.delta;
    auto& r = stts_.back();
    return r.firstTime + (int64_t)(i - r.firstSample) * r.delta;
}

size_t Mp4Demuxer::sampleAt(int64_t t) const {
    for (auto& r : stts_) {
        int64_t end = r.firstTime + (int64_t)r.count * r.delta;
        if (t < end && r.delta) return (size_t)(r.firstSample + (t - r.firstTime) / r.delta);
    }
    return samples.size();
}

int64_t Mp4Demuxer::bitrate() const {
    if (!timescale || !mediaDuration) return 0;
    int64_t bytes = 0;
    for (auto& s : samples) bytes += s.size;
    return bytes * 8 * (int64_t)timescale / mediaDuration;
}

bool Mp4Demuxer::parseBoxes(int64_t start, int64_t end, int depth) {
    int64_t pos = start;
    while (pos + 8 <= end) {
        uint8_t h[16];
        src_->seek(pos);
        if (!src_->readFully(h, 8)) break;
        uint64_t size = be32(h);
        uint32_t type = be32(h + 4);
        int64_t hdr = 8;
        if (size == 1) {
            if (!src_->readFully(h + 8, 8)) break;
            size = be64(h + 8); hdr = 16;
        } else if (size == 0) {
            size = (uint64_t)(end - pos);
        }
        if (size < (uint64_t)hdr || pos + (int64_t)size > end + 8) break;  // tolera última caixa truncada
        int64_t bodyStart = pos + hdr, bodyEnd = std::min<int64_t>(pos + (int64_t)size, end);
        switch (type) {
            case fourcc("moov"): case fourcc("udta"): case fourcc("ilst"):
                parseBoxes(bodyStart, bodyEnd, depth + 1);
                break;
            case fourcc("meta"): {
                // 'meta' do MP4 é fullbox; o do QuickTime não.
                uint8_t v[4]; src_->seek(bodyStart); src_->readFully(v, 4);
                parseBoxes(be32(v) == 0 ? bodyStart + 4 : bodyStart, bodyEnd, depth + 1);
                break;
            }
            case fourcc("----"): parseItunSmpb(bodyStart, bodyEnd); break;
            case fourcc("mvhd"): {
                uint8_t b[32]; src_->seek(bodyStart);
                if (src_->readFully(b, 32)) movieTimescale_ = b[0] == 1 ? be32(b + 20) : be32(b + 12);
                break;
            }
            case fourcc("trak"):
                if (!haveAudio_) {
                    t_ = Track();
                    parseTrak(bodyStart, bodyEnd);
                    if (t_.audio && t_.codec) haveAudio_ = true;
                }
                break;
            default: break;
        }
        pos += (int64_t)size;
    }
    return true;
}

bool Mp4Demuxer::parseTrak(int64_t start, int64_t end) {
    int64_t pos = start;
    while (pos + 8 <= end) {
        uint8_t h[16];
        src_->seek(pos);
        if (!src_->readFully(h, 8)) break;
        uint64_t size = be32(h);
        uint32_t type = be32(h + 4);
        int64_t hdr = 8;
        if (size == 1) { src_->readFully(h + 8, 8); size = be64(h + 8); hdr = 16; }
        else if (size == 0) size = (uint64_t)(end - pos);
        if (size < (uint64_t)hdr) break;
        int64_t bs = pos + hdr, be = std::min<int64_t>(pos + (int64_t)size, end);
        int64_t len = be - bs;
        auto body = [&](int64_t max) {
            std::vector<uint8_t> v((size_t)std::min<int64_t>(len, max));
            src_->seek(bs); src_->readFully(v.data(), (int64_t)v.size());
            return v;
        };
        const int64_t kMaxTable = 64ll << 20;
        switch (type) {
            case fourcc("mdia"): case fourcc("minf"): case fourcc("stbl"): case fourcc("edts"):
                parseTrak(bs, be);
                break;
            case fourcc("hdlr"): {
                auto b = body(12);
                if (b.size() >= 12 && be32(&b[8]) == fourcc("soun")) t_.audio = true;
                break;
            }
            case fourcc("mdhd"): {
                auto b = body(32);
                if (b.size() >= 24) t_.timescale = b[0] == 1 ? be32(&b[20]) : be32(&b[12]);
                break;
            }
            case fourcc("elst"): {
                auto b = body(4096);
                if (b.size() < 8) break;
                int v = b[0];
                uint32_t n = be32(&b[4]);
                size_t p = 8, es = v == 1 ? 20 : 12;
                for (uint32_t i = 0; i < n && p + es <= b.size(); i++, p += es) {
                    int64_t dur = v == 1 ? (int64_t)be64(&b[p]) : be32(&b[p]);
                    int64_t mt = v == 1 ? (int64_t)be64(&b[p + 8]) : (int32_t)be32(&b[p + 4]);
                    if (mt == -1) continue;            // edição vazia
                    t_.editMediaTime = mt; t_.editDuration = dur;
                    break;
                }
                break;
            }
            case fourcc("stsd"): parseStsd(bs, be); break;
            case fourcc("stts"): {
                auto b = body(kMaxTable);
                if (b.size() < 8) break;
                uint32_t n = be32(&b[4]);
                for (uint32_t i = 0; i < n && 8 + i * 8 + 8 <= b.size(); i++)
                    t_.stts.push_back({be32(&b[8 + i * 8]), be32(&b[12 + i * 8])});
                break;
            }
            case fourcc("stsc"): {
                auto b = body(kMaxTable);
                if (b.size() < 8) break;
                uint32_t n = be32(&b[4]);
                for (uint32_t i = 0; i < n && 8 + i * 12 + 12 <= b.size(); i++)
                    t_.stsc.push_back({be32(&b[8 + i * 12]), be32(&b[12 + i * 12])});
                break;
            }
            case fourcc("stsz"): {
                auto b = body(kMaxTable);
                if (b.size() < 12) break;
                t_.fixedSize = be32(&b[4]);
                t_.count = be32(&b[8]);
                if (!t_.fixedSize)
                    for (uint32_t i = 0; i < t_.count && 12 + i * 4 + 4 <= b.size(); i++) t_.sizes.push_back(be32(&b[12 + i * 4]));
                break;
            }
            case fourcc("stz2"): {
                auto b = body(kMaxTable);
                if (b.size() < 12) break;
                int fs = b[7];
                uint32_t n = be32(&b[8]);
                for (uint32_t i = 0; i < n; i++) {
                    uint32_t v = 0;
                    if (fs == 4) { size_t p = 12 + i / 2; if (p >= b.size()) break; v = (i & 1) ? b[p] & 15 : b[p] >> 4; }
                    else if (fs == 8) { if (12 + i >= b.size()) break; v = b[12 + i]; }
                    else { if (12 + i * 2 + 2 > b.size()) break; v = be16(&b[12 + i * 2]); }
                    t_.sizes.push_back(v);
                }
                break;
            }
            case fourcc("stco"): case fourcc("co64"): {
                auto b = body(kMaxTable);
                if (b.size() < 8) break;
                uint32_t n = be32(&b[4]);
                bool w = type == fourcc("co64");
                for (uint32_t i = 0; i < n; i++) {
                    size_t p = 8 + (size_t)i * (w ? 8 : 4);
                    if (p + (w ? 8 : 4) > b.size()) break;
                    t_.chunkOffsets.push_back(w ? (int64_t)be64(&b[p]) : (int64_t)be32(&b[p]));
                }
                break;
            }
            default: break;
        }
        pos += (int64_t)size;
    }
    return true;
}

bool Mp4Demuxer::parseStsd(int64_t start, int64_t end) {
    std::vector<uint8_t> b((size_t)std::min<int64_t>(end - start, 1 << 20));
    src_->seek(start);
    if (!src_->readFully(b.data(), (int64_t)b.size()) || b.size() < 16) return false;
    // fullbox(4) + entry_count(4) + primeira entrada
    size_t p = 8;
    uint32_t esize = be32(&b[p]);
    if (p + esize > b.size() || esize < 36) return false;
    t_.codec = be32(&b[p + 4]);
    const uint8_t* e = &b[p + 8];               // após size/type
    // 6 reservados + 2 data_ref_index
    int version = be16(e + 8);
    t_.channels = be16(e + 16);
    t_.bits = be16(e + 18);
    t_.rate = (int)(be32(e + 24) >> 16);
    size_t child = 8 + 28;
    if (version == 1) child += 16;
    else if (version == 2) {
        child += 36;
        if (esize >= 8 + 28 + 36) {
            uint64_t rbits = be64(e + 32);
            double r; memcpy(&r, &rbits, 8);
            t_.rate = (int)r;
            t_.channels = (int)be32(e + 40);
        }
    }
    // caixas filhas (esds, wave, alac...)
    std::vector<std::pair<size_t, size_t>> stack{{p + child, p + esize}};
    while (!stack.empty()) {
        auto [cs, ce] = stack.back(); stack.pop_back();
        size_t q = cs;
        while (q + 8 <= ce) {
            uint32_t sz = be32(&b[q]), ty = be32(&b[q + 4]);
            if (sz < 8 || q + sz > ce) break;
            if (ty == fourcc("esds")) {
                parseEsds(std::vector<uint8_t>(b.begin() + q + 12, b.begin() + q + sz));
            } else if (ty == fourcc("wave")) {
                stack.push_back({q + 8, q + sz});
            } else if (ty == fourcc("alac") && t_.codec == fourcc("alac")) {
                // cookie do ALAC: fullbox de 'alac' com 24 bytes de configuração
                if (sz >= 12 + 24) t_.config.assign(b.begin() + q + 12, b.begin() + q + sz);
            }
            q += sz;
        }
    }
    return true;
}

static int descLen(const std::vector<uint8_t>& b, size_t& p) {
    int len = 0;
    for (int i = 0; i < 4 && p < b.size(); i++) {
        uint8_t c = b[p++];
        len = (len << 7) | (c & 0x7f);
        if (!(c & 0x80)) break;
    }
    return len;
}

void Mp4Demuxer::parseEsds(const std::vector<uint8_t>& b) {
    size_t p = 0;
    while (p + 2 <= b.size()) {
        int tag = b[p++];
        int len = descLen(b, p);
        size_t end = std::min(b.size(), p + (size_t)len);
        if (tag == 0x03) {                       // ES_Descriptor
            if (p + 3 > end) return;
            int flags = b[p + 2];
            p += 3;
            if (flags & 0x80) p += 2;
            if (flags & 0x40) { if (p < end) p += 1 + b[p]; }
            if (flags & 0x20) p += 2;
            continue;                            // desce nos sub-descritores
        }
        if (tag == 0x04) {                       // DecoderConfigDescriptor
            if (p + 13 > end) return;
            t_.objectType = b[p];
            p += 13;
            continue;
        }
        if (tag == 0x05) {                       // DecoderSpecificInfo
            t_.config.assign(b.begin() + p, b.begin() + end);
            return;
        }
        p = end;
    }
}

void Mp4Demuxer::parseItunSmpb(int64_t start, int64_t end) {
    if (end - start > 4096) return;
    std::vector<uint8_t> b((size_t)(end - start));
    src_->seek(start);
    if (!src_->readFully(b.data(), (int64_t)b.size())) return;
    std::string s(b.begin(), b.end());
    if (s.find("iTunSMPB") == std::string::npos) return;
    size_t d = s.rfind("data");
    if (d == std::string::npos || d + 12 > s.size()) return;
    std::string v = s.substr(d + 12);
    unsigned a = 0, prime = 0, pad = 0;
    unsigned long long len = 0;
    if (sscanf(v.c_str(), " %x %x %x %llx", &a, &prime, &pad, &len) >= 4) {
        smpbSkip_ = prime;
        smpbLength_ = (int64_t)len;
    }
}

} // namespace pm
