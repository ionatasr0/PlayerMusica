#include "AsfDemuxer.h"
#include <cstring>

namespace pm {

static const uint8_t kGuidHeader[16] = {0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11, 0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};
static const uint8_t kGuidFileProps[16] = {0xA1, 0xDC, 0xAB, 0x8C, 0x47, 0xA9, 0xCF, 0x11, 0x8E, 0xE4, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65};
static const uint8_t kGuidStreamProps[16] = {0x91, 0x07, 0xDC, 0xB7, 0xB7, 0xA9, 0xCF, 0x11, 0x8E, 0xE6, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65};
static const uint8_t kGuidAudio[16] = {0x40, 0x9E, 0x69, 0xF8, 0x4D, 0x5B, 0xCF, 0x11, 0xA8, 0xFD, 0x00, 0x80, 0x5F, 0x5C, 0x44, 0x2B};
static const uint8_t kGuidAudioSpread[16] = {0x50, 0xCD, 0xC3, 0xBF, 0x8F, 0x61, 0xCF, 0x11, 0x8B, 0xB2, 0x00, 0xAA, 0x00, 0xB4, 0xE2, 0x20};
static const uint8_t kGuidData[16] = {0x36, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11, 0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};

static inline uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static inline uint64_t rd64(const uint8_t* p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }

bool AsfDemuxer::open(Source* src, std::string* error) {
    src_ = src;
    uint8_t h[30];
    src->seek(0);
    if (src->read(h, 30) != 30 || memcmp(h, kGuidHeader, 16) != 0) { *error = "ASF: cabeçalho inválido"; return false; }
    uint64_t hdrSize = rd64(h + 16);
    if (hdrSize < 30 || hdrSize > (64u << 20)) { *error = "ASF: cabeçalho inválido"; return false; }
    std::vector<uint8_t> hdr(hdrSize - 30);
    if (src->read(hdr.data(), hdr.size()) != (int64_t)hdr.size()) { *error = "ASF: cabeçalho truncado"; return false; }
    size_t pos = 0;
    while (pos + 24 <= hdr.size()) {
        const uint8_t* o = &hdr[pos];
        uint64_t sz = rd64(o + 16);
        if (sz < 24 || pos + sz > hdr.size()) break;
        const uint8_t* b = o + 24;
        size_t len = sz - 24;
        if (memcmp(o, kGuidFileProps, 16) == 0 && len >= 80) {
            packetCount = (int64_t)rd64(b + 32);
            playDuration100ns = (int64_t)rd64(b + 40);
            prerollMs = (int64_t)rd64(b + 56);
            uint32_t minPkt = rd32(b + 68), maxPkt = rd32(b + 72);
            if (minPkt == maxPkt) packetSize_ = minPkt;
        } else if (memcmp(o, kGuidStreamProps, 16) == 0 && len >= 54 && stream_ < 0 && memcmp(b, kGuidAudio, 16) == 0) {
            uint32_t tsLen = rd32(b + 40), ecLen = rd32(b + 44);
            int num = rd16(b + 48) & 0x7F;
            const uint8_t* ts = b + 54;
            if (54 + (size_t)tsLen + ecLen > len || tsLen < 16) { pos += sz; continue; }
            formatTag = rd16(ts);
            channels = rd16(ts + 2);
            sampleRate = (int)rd32(ts + 4);
            avgBytesPerSec = (int)rd32(ts + 8);
            blockAlign = rd16(ts + 12);
            bitsPerSample = rd16(ts + 14);
            if (tsLen >= 18) {
                int cb = rd16(ts + 16);
                if (18 + (size_t)cb <= tsLen) extradata.assign(ts + 18, ts + 18 + cb);
            }
            if (memcmp(b + 16, kGuidAudioSpread, 16) == 0 && ecLen >= 5) {
                const uint8_t* ec = ts + tsLen;
                span_ = ec[0];
                virtPacketLen_ = rd16(ec + 1);
                virtChunkLen_ = rd16(ec + 3);
            }
            stream_ = num;
        }
        pos += sz;
    }
    if (stream_ < 0) { *error = "ASF: nenhum fluxo de áudio"; return false; }
    if (packetSize_ <= 0) { *error = "ASF: tamanho de pacote variável não suportado"; return false; }
    // objeto de dados logo após o cabeçalho
    uint8_t d[50];
    if (src->read(d, 50) != 50 || memcmp(d, kGuidData, 16) != 0) { *error = "ASF: objeto de dados ausente"; return false; }
    dataStart_ = (int64_t)hdrSize + 50;
    int64_t avail = (src->size() - dataStart_) / packetSize_;
    if (packetCount <= 0 || packetCount > avail) packetCount = avail;
    if (span_ > 1 && (virtPacketLen_ <= 0 || virtChunkLen_ <= 0 || virtPacketLen_ % virtChunkLen_ || virtPacketLen_ * span_ > (1 << 20)))
        span_ = 1;
    seekPacket(0);
    return true;
}

void AsfDemuxer::seekPacket(int64_t index) {
    curPacket_ = index;
    payloads_.clear();
    payloadPos_ = 0;
    asm_.clear();
    asmActive_ = false;
}

bool AsfDemuxer::readPacket(int64_t index) {
    payloads_.clear();
    payloadPos_ = 0;
    if (index >= packetCount) return false;
    std::vector<uint8_t> pk(packetSize_);
    src_->seek(dataStart_ + index * packetSize_);
    if (src_->read(pk.data(), packetSize_) != packetSize_) return false;
    const uint8_t* p = pk.data();
    const uint8_t* end = p + packetSize_;
    auto need = [&](int n) { return p + n <= end; };
    auto var = [&](int type, uint32_t def) -> uint32_t {
        switch (type & 3) {
            case 1: { if (!need(1)) return def; uint32_t v = p[0]; p += 1; return v; }
            case 2: { if (!need(2)) return def; uint32_t v = rd16(p); p += 2; return v; }
            case 3: { if (!need(4)) return def; uint32_t v = rd32(p); p += 4; return v; }
            default: return def;
        }
    };
    if (!need(1)) return true;
    int flags = *p++;
    if (flags & 0x80) {                        // dados de correção de erro
        p += flags & 0x0F;
        if (!need(2)) return true;
        flags = *p++;
    }
    if (!need(1)) return true;
    int props = *p++;
    uint32_t pktLen = var(flags >> 5, (uint32_t)packetSize_);
    var(flags >> 1, 0);                        // sequência
    uint32_t pad = var(flags >> 3, 0);
    if (!need(6)) return true;
    p += 6;                                    // send time + duração
    if (pktLen > (uint32_t)packetSize_ || pad > pktLen) return true;
    const uint8_t* pktEnd = pk.data() + pktLen - pad;
    if (pktEnd < p) return true;
    int nPayloads = 1, lenType = 0;
    bool multi = flags & 1;
    if (multi) {
        if (!need(1)) return true;
        nPayloads = *p & 0x3F;
        lenType = *p >> 6;
        p++;
    }
    for (int i = 0; i < nPayloads && p < pktEnd; i++) {
        if (p + 1 > pktEnd) break;
        int stream = *p++ & 0x7F;
        uint32_t objNum = var(props >> 4, 0);
        uint32_t offset = var(props >> 2, 0);
        uint32_t replic = var(props, 0);
        if (p + replic > pktEnd) break;
        uint32_t objSize = 0;
        int64_t time = -1;
        bool compressed = false;
        int timeDelta = 0;
        if (replic >= 8) {
            objSize = rd32(p);
            time = rd32(p + 4);
        } else if (replic == 1) {
            compressed = true;
            time = offset;
            timeDelta = p[0];
        }
        p += replic;
        uint32_t plen = multi ? var(lenType, 0) : (uint32_t)(pktEnd - p);
        if (p + plen > pktEnd) plen = (uint32_t)(pktEnd - p);
        if (stream == stream_) {
            if (compressed) {
                const uint8_t* q = p;
                const uint8_t* qe = p + plen;
                int k = 0;
                while (q < qe) {
                    uint32_t n = *q++;
                    if (q + n > qe) break;
                    Payload pl{stream, objNum + k, 0, n, time + (int64_t)k * timeDelta, std::vector<uint8_t>(q, q + n), true};
                    payloads_.push_back(std::move(pl));
                    q += n;
                    k++;
                }
            } else {
                Payload pl{stream, objNum, offset, objSize, time, std::vector<uint8_t>(p, p + plen), false};
                payloads_.push_back(std::move(pl));
            }
        }
        p += plen;
    }
    return true;
}

bool AsfDemuxer::next(Object& o) {
    for (;;) {
        while (payloadPos_ < payloads_.size()) {
            Payload& pl = payloads_[payloadPos_++];
            if (pl.whole) {
                o.data = std::move(pl.data);
                o.timeMs = pl.time - prerollMs;
                return true;
            }
            if (pl.offset == 0) {
                asm_.clear();
                asmActive_ = true;
                asmSize_ = pl.objSize;
                asmObj_ = pl.objNum;
                asmTime_ = pl.time;
            } else if (!asmActive_ || pl.objNum != asmObj_ || pl.offset != asm_.size()) {
                asmActive_ = false;       // fragmento órfão (após um seek): descarta
                continue;
            }
            asm_.insert(asm_.end(), pl.data.begin(), pl.data.end());
            if (asmSize_ == 0 || asm_.size() >= asmSize_) {
                asmActive_ = false;
                if (asmSize_ && asm_.size() > asmSize_) asm_.resize(asmSize_);
                o.data = std::move(asm_);
                asm_.clear();
                o.timeMs = asmTime_ - prerollMs;
                // desembaralha o áudio disperso (span > 1)
                if (span_ > 1 && o.data.size() == (size_t)virtPacketLen_ * span_) {
                    std::vector<uint8_t> out(o.data.size());
                    const int cpv = virtPacketLen_ / virtChunkLen_;
                    const int nChunks = (int)(o.data.size() / virtChunkLen_);
                    for (int off = 0; off < nChunks; off++) {
                        int row = off / span_, col = off % span_;
                        int idx = row + col * cpv;
                        memcpy(&out[(size_t)off * virtChunkLen_], &o.data[(size_t)idx * virtChunkLen_], virtChunkLen_);
                    }
                    o.data.swap(out);
                }
                return true;
            }
        }
        if (!readPacket(curPacket_)) return false;
        curPacket_++;
    }
}

int64_t AsfDemuxer::firstObjectTime(int64_t index) {
    if (!readPacket(index)) return -1;
    for (auto& pl : payloads_)
        if (pl.whole || pl.offset == 0) return pl.time;
    return -1;
}

int64_t AsfDemuxer::seekTime(int64_t targetMs) {
    int64_t target = targetMs + prerollMs;
    int64_t lo = 0, hi = packetCount - 1, best = 0, bestT = prerollMs;
    while (lo <= hi) {
        int64_t mid = (lo + hi) / 2;
        int64_t t = -1, m = mid;
        while (m <= hi && (t = firstObjectTime(m)) < 0) m++;
        if (t < 0) { hi = mid - 1; continue; }
        if (t <= target) { best = m; bestT = t; lo = m + 1; }
        else hi = mid - 1;
    }
    seekPacket(best);
    return bestT - prerollMs;
}

} // namespace pm
