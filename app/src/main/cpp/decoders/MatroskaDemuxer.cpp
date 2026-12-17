#include "MatroskaDemuxer.h"
#include <algorithm>
#include <cstring>

namespace pm {

namespace {
// IDs (com o marcador de comprimento, como aparecem no arquivo)
constexpr uint32_t kEbml = 0x1A45DFA3, kDocType = 0x4282, kSegment = 0x18538067;
constexpr uint32_t kSeekHead = 0x114D9B74, kInfo = 0x1549A966, kTracks = 0x1654AE6B, kCluster = 0x1F43B675;
constexpr uint32_t kCues = 0x1C53BB6B, kTags = 0x1254C367, kChapters = 0x1043A770, kAttachments = 0x1941A469;
constexpr uint32_t kTimecodeScale = 0x2AD7B1, kDuration = 0x4489;
constexpr uint32_t kTrackEntry = 0xAE, kTrackNumber = 0xD7, kTrackType = 0x83, kCodecId = 0x86, kCodecPrivate = 0x63A2;
constexpr uint32_t kCodecDelay = 0x56AA, kSeekPreRoll = 0x56BB, kAudio = 0xE1, kSamplingFreq = 0xB5, kChannels = 0x9F;
constexpr uint32_t kFlagEnabled = 0xB9;
constexpr uint32_t kContentEncodings = 0x6D80, kContentEncoding = 0x6240, kEncodingType = 0x5033;
constexpr uint32_t kCompression = 0x5034, kCompAlgo = 0x4254, kCompSettings = 0x4255;
constexpr uint32_t kTimecode = 0xE7, kSimpleBlock = 0xA3, kBlockGroup = 0xA0, kBlock = 0xA1, kDiscardPadding = 0x75A2;

constexpr int64_t kMaxPrivate = 16 << 20, kMaxBlock = 64 << 20;

bool isTopLevel(uint32_t id) {
    return id == kCluster || id == kCues || id == kTags || id == kChapters || id == kAttachments ||
           id == kSeekHead || id == kInfo || id == kTracks || id == kEbml || id == kSegment;
}
}  // namespace

bool MatroskaDemuxer::readVint(int64_t& value, int& len, bool keepMarker) {
    int b = src_->readU8();
    if (b <= 0) return false;                     // 0 = comprimento > 8, inválido
    len = 1;
    while (!(b & (0x80 >> (len - 1)))) len++;
    uint64_t v = keepMarker ? (uint64_t)b : (uint64_t)(b & (0xFF >> len));
    bool allOnes = (b & (0xFF >> len)) == (0xFF >> len);
    for (int i = 1; i < len; i++) {
        int c = src_->readU8();
        if (c < 0) return false;
        v = v << 8 | (uint64_t)c;
        if (c != 0xFF) allOnes = false;
    }
    value = (!keepMarker && allOnes) ? -1 : (int64_t)v;
    return true;
}

bool MatroskaDemuxer::readHeader(int64_t pos, uint32_t& id, int64_t& size, int& hlen) {
    if (pos < 0 || pos >= fileSize_ || !src_->seek(pos)) return false;
    int64_t v;
    int l1, l2;
    if (!readVint(v, l1, true) || l1 > 4) return false;
    id = (uint32_t)v;
    if (!readVint(size, l2, false)) return false;
    hlen = l1 + l2;
    return true;
}

uint64_t MatroskaDemuxer::readUInt(int64_t pos, int64_t size) {
    if (size < 0 || size > 8 || !src_->seek(pos)) return 0;
    uint64_t v = 0;
    for (int i = 0; i < size; i++) {
        int c = src_->readU8();
        if (c < 0) return 0;
        v = v << 8 | (uint64_t)c;
    }
    return v;
}

double MatroskaDemuxer::readFloat(int64_t pos, int64_t size) {
    if ((size != 4 && size != 8) || !src_->seek(pos)) return 0;
    uint64_t v = readUInt(pos, size);
    if (size == 4) { uint32_t u = (uint32_t)v; float f; memcpy(&f, &u, 4); return f; }
    double d; memcpy(&d, &v, 8); return d;
}

std::string MatroskaDemuxer::readString(int64_t pos, int64_t size) {
    if (size < 0 || size > 4096 || !src_->seek(pos)) return {};
    std::string s((size_t)size, '\0');
    if (!src_->readFully(&s[0], size)) return {};
    s.resize(strnlen(s.c_str(), s.size()));
    // só ASCII imprimível: estes textos podem acabar numa mensagem de erro (JNI exige UTF-8 válido)
    for (char& ch : s) if ((unsigned char)ch < 0x20 || (unsigned char)ch > 0x7E) ch = '?';
    if (s.size() > 64) s.resize(64);
    return s;
}

void MatroskaDemuxer::parseInfo(int64_t pos, int64_t end) {
    double dur = -1;
    while (pos < end) {
        uint32_t id; int64_t sz; int hl;
        if (!readHeader(pos, id, sz, hl) || sz < 0) break;
        int64_t d = pos + hl;
        if (id == kTimecodeScale) { uint64_t s = readUInt(d, sz); if (s > 0 && s < 1000000000ull) timecodeScale_ = (int64_t)s; }
        else if (id == kDuration) dur = readFloat(d, sz);
        pos = d + sz;
    }
    if (dur > 0) durationNs = dur * (double)timecodeScale_;
}

void MatroskaDemuxer::parseTracks(int64_t pos, int64_t end) {
    while (pos < end) {
        uint32_t id; int64_t sz; int hl;
        if (!readHeader(pos, id, sz, hl) || sz < 0) break;
        int64_t d = pos + hl, e = std::min(d + sz, end);
        pos = d + sz;
        if (id != kTrackEntry || codec != Codec::Unknown) continue;
        uint64_t num = 0, type = 0, delay = 0, preroll = 0, enabled = 1;
        std::string cid;
        std::vector<uint8_t> priv, strip;
        double rate = 0;
        int ch = 0;
        bool badEncoding = false;
        for (int64_t p = d; p < e;) {
            uint32_t cid2; int64_t s2; int h2;
            if (!readHeader(p, cid2, s2, h2) || s2 < 0) break;
            int64_t d2 = p + h2;
            switch (cid2) {
                case kTrackNumber: num = readUInt(d2, s2); break;
                case kTrackType: type = readUInt(d2, s2); break;
                case kFlagEnabled: enabled = readUInt(d2, s2); break;
                case kCodecId: cid = readString(d2, s2); break;
                case kCodecDelay: delay = readUInt(d2, s2); break;
                case kSeekPreRoll: preroll = readUInt(d2, s2); break;
                case kCodecPrivate:
                    if (s2 <= kMaxPrivate && src_->seek(d2)) {
                        priv.resize((size_t)s2);
                        if (!src_->readFully(priv.data(), s2)) priv.clear();
                    }
                    break;
                case kAudio:
                    for (int64_t q = d2; q < d2 + s2;) {
                        uint32_t i3; int64_t s3; int h3;
                        if (!readHeader(q, i3, s3, h3) || s3 < 0) break;
                        if (i3 == kSamplingFreq) rate = readFloat(q + h3, s3);
                        else if (i3 == kChannels) ch = (int)std::min<uint64_t>(readUInt(q + h3, s3), 255);
                        q += h3 + s3;
                    }
                    break;
                case kContentEncodings:
                    // só aceitamos "header stripping"; zlib, bzip, lzo e criptografia ficam de fora
                    for (int64_t q = d2; q < d2 + s2;) {
                        uint32_t i3; int64_t s3; int h3;
                        if (!readHeader(q, i3, s3, h3) || s3 < 0) { badEncoding = true; break; }
                        if (i3 == kContentEncoding) {
                            uint64_t etype = 0, algo = 0;
                            bool hasComp = false;
                            for (int64_t r = q + h3; r < q + h3 + s3;) {
                                uint32_t i4; int64_t s4; int h4;
                                if (!readHeader(r, i4, s4, h4) || s4 < 0) { badEncoding = true; break; }
                                if (i4 == kEncodingType) etype = readUInt(r + h4, s4);
                                else if (i4 == kCompression) {
                                    hasComp = true;
                                    for (int64_t t = r + h4; t < r + h4 + s4;) {
                                        uint32_t i5; int64_t s5; int h5;
                                        if (!readHeader(t, i5, s5, h5) || s5 < 0) { badEncoding = true; break; }
                                        if (i5 == kCompAlgo) algo = readUInt(t + h5, s5);
                                        else if (i5 == kCompSettings && s5 <= 4096 && src_->seek(t + h5)) {
                                            strip.resize((size_t)s5);
                                            if (!src_->readFully(strip.data(), s5)) badEncoding = true;
                                        }
                                        t += h5 + s5;
                                    }
                                }
                                r += h4 + s4;
                            }
                            if (etype != 0 || !hasComp || algo != 3) badEncoding = true;
                        }
                        q += h3 + s3;
                    }
                    break;
                default: break;
            }
            p = d2 + s2;
        }
        Codec c = cid == "A_OPUS" ? Codec::Opus : cid == "A_VORBIS" ? Codec::Vorbis : Codec::Unknown;
        if (type != 2 || !enabled || num == 0) continue;
        if (codecId.empty()) codecId = cid;                       // para a mensagem de erro
        if (c == Codec::Unknown || badEncoding) continue;
        codec = c;
        codecId = cid;
        trackNumber_ = num;
        codecPrivate = std::move(priv);
        stripPrefix_ = std::move(strip);
        sampleRate = rate;
        channels = ch;
        codecDelayNs = (int64_t)std::min<uint64_t>(delay, (uint64_t)INT64_MAX);
        seekPreRollNs = (int64_t)std::min<uint64_t>(preroll, (uint64_t)INT64_MAX);
    }
}

int64_t MatroskaDemuxer::scanUnknownCluster(int64_t pos, int64_t limit, int64_t* tsNs) {
    while (pos < limit) {
        uint32_t id; int64_t sz; int hl;
        if (!readHeader(pos, id, sz, hl) || isTopLevel(id) || sz < 0) return pos;
        if (id == kTimecode && tsNs) *tsNs = (int64_t)readUInt(pos + hl, sz) * timecodeScale_;
        pos += hl + sz;
    }
    return std::min(pos, limit);
}

bool MatroskaDemuxer::open(Source* src, std::string* error) {
    src_ = src;
    fileSize_ = src->size();
    uint32_t id; int64_t sz; int hl;
    if (!readHeader(0, id, sz, hl) || id != kEbml || sz < 0) { *error = "Matroska: cabeçalho EBML inválido"; return false; }
    std::string doc;
    for (int64_t p = hl; p < hl + sz;) {
        uint32_t i2; int64_t s2; int h2;
        if (!readHeader(p, i2, s2, h2) || s2 < 0) break;
        if (i2 == kDocType) doc = readString(p + h2, s2);
        p += h2 + s2;
    }
    if (doc != "webm" && doc != "matroska") { *error = "Matroska: tipo de documento \"" + doc + "\" não suportado"; return false; }
    docType = doc;

    // Segment (pula elementos Void/CRC antes dele)
    int64_t pos = hl + sz, segEnd = fileSize_;
    for (;;) {
        if (!readHeader(pos, id, sz, hl)) { *error = "Matroska: segmento ausente"; return false; }
        if (id == kSegment) break;
        if (sz < 0) { *error = "Matroska: segmento ausente"; return false; }
        pos += hl + sz;
    }
    if (sz >= 0) segEnd = std::min(fileSize_, pos + hl + sz);
    pos += hl;

    // Percorre o segmento: Info, Tracks e índice de clusters.
    while (pos < segEnd) {
        if (!readHeader(pos, id, sz, hl)) break;
        int64_t d = pos + hl;
        if (id == kCluster) {
            Cluster c;
            c.dataStart = d;
            if (sz < 0) {
                c.dataEnd = scanUnknownCluster(d, segEnd, &c.tsNs);
            } else {
                c.dataEnd = std::min(d + sz, segEnd);
                // o Timecode costuma ser o 1º filho
                for (int64_t p = d; p < c.dataEnd;) {
                    uint32_t i2; int64_t s2; int h2;
                    if (!readHeader(p, i2, s2, h2) || s2 < 0) break;
                    if (i2 == kTimecode) { c.tsNs = (int64_t)readUInt(p + h2, s2) * timecodeScale_; break; }
                    if (i2 == kSimpleBlock || i2 == kBlockGroup) break;
                    p += h2 + s2;
                }
            }
            if (c.dataEnd <= c.dataStart) break;
            clusters_.push_back(c);
            pos = c.dataEnd;
            continue;
        }
        if (sz < 0) break;                       // outro elemento de tamanho desconhecido: para aqui
        int64_t end = std::min(d + sz, segEnd);
        if (id == kInfo) parseInfo(d, end);
        else if (id == kTracks) parseTracks(d, end);
        pos = d + sz;
    }
    if (codec == Codec::Unknown) {
        *error = codecId.empty() ? "Matroska: nenhuma faixa de áudio" : "Matroska: codec " + codecId + " não suportado";
        return false;
    }
    if (clusters_.empty()) { *error = "Matroska: sem dados de áudio"; return false; }
    rewind();
    return true;
}

void MatroskaDemuxer::parseBlock(int64_t pos, int64_t size, int64_t clusterTs, int64_t discardNs, std::deque<Packet>& out,
                                 size_t headLimit) {
    if (size < 4 || size > kMaxBlock || !src_->seek(pos)) return;
    int64_t track; int tl;
    if (!readVint(track, tl, false) || track != (int64_t)trackNumber_) return;
    uint8_t h[3];
    if (!src_->readFully(h, 3)) return;
    int64_t rel = (int16_t)(h[0] << 8 | h[1]);
    int lacing = (h[2] >> 1) & 3;
    int64_t left = size - tl - 3;
    std::vector<int64_t> sizes;
    if (lacing == 0) {
        sizes.push_back(left);
    } else {
        int n = src_->readU8();
        if (n < 0) return;
        n += 1;
        left -= 1;
        if (lacing == 1) {                        // Xiph
            int64_t sum = 0;
            for (int i = 0; i < n - 1; i++) {
                int64_t s = 0;
                int c;
                do { c = src_->readU8(); if (c < 0) return; s += c; left--; } while (c == 255);
                sizes.push_back(s);
                sum += s;
            }
            sizes.push_back(left - sum);
        } else if (lacing == 2) {                 // tamanho fixo
            if (left % n) return;
            sizes.assign((size_t)n, left / n);
        } else {                                  // EBML
            int64_t s; int l;
            if (!readVint(s, l, false) || s < 0) return;
            left -= l;
            sizes.push_back(s);
            int64_t sum = s;
            for (int i = 1; i < n - 1; i++) {
                int64_t raw;
                if (!readVint(raw, l, false) || raw < 0) return;
                left -= l;
                int64_t bias = ((int64_t)1 << (7 * l - 1)) - 1;
                s += raw - bias;
                if (s < 0) return;
                sizes.push_back(s);
                sum += s;
            }
            sizes.push_back(left - sum);
        }
        int64_t sum = 0;
        for (int64_t s : sizes) { if (s < 0) return; sum += s; }
        if (sum != left) return;
    }
    if (left < 0) return;
    int64_t framePos = src_->tell();
    for (size_t i = 0; i < sizes.size(); i++) {
        Packet p;
        int64_t take = headLimit ? std::min<int64_t>(sizes[i], (int64_t)headLimit) : sizes[i];
        p.data.resize(stripPrefix_.size() + (size_t)take);
        if (!stripPrefix_.empty()) memcpy(p.data.data(), stripPrefix_.data(), stripPrefix_.size());
        if (take > 0 && (!src_->seek(framePos) || !src_->readFully(p.data.data() + stripPrefix_.size(), take))) return;
        framePos += sizes[i];
        if (i == 0) p.ptsNs = clusterTs + rel * timecodeScale_;
        if (i + 1 == sizes.size()) p.discardNs = discardNs;
        out.push_back(std::move(p));
    }
}

void MatroskaDemuxer::readCluster(size_t idx, std::deque<Packet>& out, size_t headLimit) {
    const Cluster& c = clusters_[idx];
    for (int64_t pos = c.dataStart; pos < c.dataEnd;) {
        uint32_t id; int64_t sz; int hl;
        if (!readHeader(pos, id, sz, hl) || sz < 0) break;
        int64_t d = pos + hl;
        if (d + sz > c.dataEnd) sz = c.dataEnd - d;      // arquivo truncado: aproveita o que der
        if (id == kSimpleBlock) {
            parseBlock(d, sz, c.tsNs, 0, out, headLimit);
        } else if (id == kBlockGroup) {
            int64_t bpos = -1, bsz = 0, discard = 0;
            for (int64_t p = d; p < d + sz;) {
                uint32_t i2; int64_t s2; int h2;
                if (!readHeader(p, i2, s2, h2) || s2 < 0) break;
                if (i2 == kBlock) { bpos = p + h2; bsz = s2; }
                else if (i2 == kDiscardPadding && s2 >= 1 && s2 <= 8) {
                    uint64_t u = readUInt(p + h2, s2);
                    int shift = 64 - 8 * (int)s2;
                    discard = (int64_t)(u << shift) >> shift;     // inteiro com sinal
                }
                p += h2 + s2;
            }
            if (bpos >= 0) parseBlock(bpos, bsz, c.tsNs, discard > 0 ? discard : 0, out, headLimit);
        }
        pos = d + sz;
    }
}

bool MatroskaDemuxer::next(Packet& p) {
    while (queue_.size() < 2 && nextCluster_ < clusters_.size()) readCluster(nextCluster_++, queue_);
    if (queue_.empty()) return false;
    p = std::move(queue_.front());
    queue_.pop_front();
    p.eos = queue_.empty() && nextCluster_ >= clusters_.size();
    return true;
}

void MatroskaDemuxer::rewind() {
    queue_.clear();
    nextCluster_ = 0;
}

size_t MatroskaDemuxer::seekNs(int64_t t) {
    queue_.clear();
    auto it = std::upper_bound(clusters_.begin(), clusters_.end(), t,
                               [](int64_t v, const Cluster& c) { return v < c.tsNs; });
    nextCluster_ = it == clusters_.begin() ? 0 : (size_t)(it - clusters_.begin() - 1);
    return nextCluster_;
}

void MatroskaDemuxer::frameHeads(size_t idx, size_t headBytes, std::vector<std::vector<uint8_t>>& out) {
    out.clear();
    if (idx >= clusters_.size()) return;
    std::deque<Packet> q;
    readCluster(idx, q, std::max<size_t>(headBytes, 1));
    for (auto& p : q) out.push_back(std::move(p.data));
}

std::vector<MatroskaDemuxer::Packet> MatroskaDemuxer::tail(int n) {
    std::deque<Packet> acc;
    for (size_t i = clusters_.size(); i-- > 0 && (int)acc.size() < n;) {
        std::deque<Packet> c;
        readCluster(i, c);
        acc.insert(acc.begin(), std::make_move_iterator(c.begin()), std::make_move_iterator(c.end()));
    }
    while ((int)acc.size() > n) acc.pop_front();
    std::vector<Packet> out(std::make_move_iterator(acc.begin()), std::make_move_iterator(acc.end()));
    if (!out.empty()) out.back().eos = true;
    return out;
}

} // namespace pm
