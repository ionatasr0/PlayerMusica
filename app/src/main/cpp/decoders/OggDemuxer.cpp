#include "OggDemuxer.h"
#include <cstring>
#include <algorithm>

namespace pm {

static uint32_t crcTable[256];
static bool crcInit = [] {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t r = i << 24;
        for (int k = 0; k < 8; k++) r = (r & 0x80000000u) ? (r << 1) ^ 0x04c11db7u : r << 1;
        crcTable[i] = r;
    }
    return true;
}();

static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

bool OggDemuxer::readPageAt(int64_t pos, Page& pg, std::vector<uint8_t>* body) {
    uint8_t h[27 + 255];
    src_->seek(pos);
    if (!src_->readFully(h, 27)) return false;
    if (memcmp(h, "OggS", 4) != 0 || h[4] != 0) return false;
    int nseg = h[26];
    if (!src_->readFully(h + 27, nseg)) return false;
    int64_t len = 0;
    for (int i = 0; i < nseg; i++) len += h[27 + i];
    std::vector<uint8_t> tmp;
    std::vector<uint8_t>& b = body ? *body : tmp;
    b.resize((size_t)len);
    if (len && !src_->readFully(b.data(), len)) return false;
    // CRC sobre o cabeçalho (com campo de CRC zerado) + corpo
    uint32_t want = le32(h + 22);
    memset(h + 22, 0, 4);
    uint32_t crc = 0;
    for (int i = 0; i < 27 + nseg; i++) crc = (crc << 8) ^ crcTable[((crc >> 24) ^ h[i]) & 0xff];
    for (int64_t i = 0; i < len; i++) crc = (crc << 8) ^ crcTable[((crc >> 24) ^ b[(size_t)i]) & 0xff];
    if (crc != want) return false;
    pg.offset = pos;
    pg.flags = h[5];
    uint64_t g = 0;
    for (int i = 7; i >= 0; i--) g = (g << 8) | h[6 + i];
    pg.granule = (int64_t)g;
    pg.serial = le32(h + 14);
    pg.nseg = nseg;
    memcpy(pg.lacing, h + 27, nseg);
    pg.bodyLen = len;
    return true;
}

int64_t OggDemuxer::findPage(int64_t pos, int64_t limit, Page& pg) {
    uint8_t buf[4096];
    while (pos < limit) {
        src_->seek(pos);
        int64_t n = src_->read(buf, std::min<int64_t>(sizeof(buf), limit - pos + 3));
        if (n < 4) return -1;
        for (int64_t i = 0; i + 3 < n; i++) {
            if (buf[i] == 'O' && buf[i + 1] == 'g' && buf[i + 2] == 'g' && buf[i + 3] == 'S') {
                if (pos + i >= limit) return -1;
                if (readPageAt(pos + i, pg, nullptr)) return pos + i;
            }
        }
        pos += n - 3;
    }
    return -1;
}

bool OggDemuxer::open(Source* src, std::string* error) {
    src_ = src;
    size_ = src->size();
    Page pg;
    int64_t p = findPage(0, std::min<int64_t>(size_, 1 << 20), pg);
    if (p < 0) { *error = "Ogg sem páginas válidas"; return false; }
    serial_ = pg.serial;
    seekRaw(p);
    skipContinued_ = false;
    return true;
}

void OggDemuxer::seekRaw(int64_t pos) {
    nextPagePos_ = pos;
    seg_ = 0; page_.nseg = 0;
    partial_.clear();
    skipContinued_ = true;
    eof_ = false;
}

bool OggDemuxer::loadNextPage() {
    for (;;) {
        Page pg;
        int64_t p = readPageAt(nextPagePos_, pg, &body_) ? nextPagePos_ : -1;
        if (p < 0) {
            p = findPage(nextPagePos_, size_, pg);
            if (p < 0) { eof_ = true; return false; }
            readPageAt(p, pg, &body_);
        }
        nextPagePos_ = p + 27 + pg.nseg + pg.bodyLen;
        if (pg.serial != serial_) continue;
        page_ = pg;
        seg_ = 0;
        bodyPos_ = 0;
        pageStart_ = p;
        if (!(pg.flags & 1)) skipContinued_ = false;          // página não continua pacote anterior
        else if (partial_.empty()) skipContinued_ = true;      // continuação sem início: descarta
        return true;
    }
}

bool OggDemuxer::next(Packet& out) {
    for (;;) {
        if (seg_ >= page_.nseg) {
            if (eof_ || !loadNextPage()) return false;
            continue;
        }
        // junta segmentos até um < 255 (fim de pacote)
        while (seg_ < page_.nseg) {
            int l = page_.lacing[seg_++];
            partial_.insert(partial_.end(), body_.begin() + bodyPos_, body_.begin() + bodyPos_ + l);
            bodyPos_ += l;
            if (l < 255) {
                // pacote completo
                bool lastOnPage = true;
                for (int k = seg_; k < page_.nseg; k++) if (page_.lacing[k] < 255) { lastOnPage = false; break; }
                // (um pacote "último" é o último que TERMINA na página)
                if (skipContinued_) {
                    skipContinued_ = false;
                    partial_.clear();
                    continue;
                }
                out.data.swap(partial_);
                partial_.clear();
                out.granule = lastOnPage ? page_.granule : -1;
                out.eos = (page_.flags & 4) && lastOnPage;
                return true;
            }
        }
    }
}

int64_t OggDemuxer::lastGranule() {
    int64_t chunk = 65536;
    for (int64_t end = size_; end > 0; end -= chunk) {
        int64_t start = std::max<int64_t>(0, end - chunk);
        int64_t best = -1, p = start;
        Page pg;
        while ((p = findPage(p, end, pg)) >= 0) {
            if (pg.serial == serial_ && pg.granule != -1) best = pg.granule;
            p += 27 + pg.nseg + pg.bodyLen;
        }
        if (best >= 0) return best;
        if (start == 0) break;
    }
    return -1;
}

int64_t OggDemuxer::seekGranule(int64_t target, int64_t dataStart) {
    int64_t lo = dataStart, hi = size_;
    int64_t bestPos = -1, bestGranule = -1;
    // bisseção por offset até sobrar uma janela pequena
    while (hi - lo > 65536) {
        int64_t mid = lo + (hi - lo) / 2;
        Page pg;
        int64_t p = mid;
        int64_t found = -1;
        // primeira página do nosso fluxo com granule definido a partir de mid
        while ((p = findPage(p, hi, pg)) >= 0) {
            if (pg.serial == serial_ && pg.granule != -1) { found = p; break; }
            p += 27 + pg.nseg + pg.bodyLen;
        }
        if (found < 0) { hi = mid; continue; }
        if (pg.granule <= target) {
            bestPos = found; bestGranule = pg.granule;
            lo = found + 27 + pg.nseg + pg.bodyLen;
        } else {
            hi = mid;
        }
    }
    // varredura linear da janela final
    int64_t p = lo;
    Page pg;
    while ((p = findPage(p, hi + 65536 < size_ ? hi + 65536 : size_, pg)) >= 0) {
        if (pg.serial == serial_ && pg.granule != -1) {
            if (pg.granule > target) break;
            bestPos = p; bestGranule = pg.granule;
        }
        p += 27 + pg.nseg + pg.bodyLen;
    }
    if (bestPos < 0) { seekRaw(dataStart); skipContinued_ = false; return -1; }
    Page bp;
    readPageAt(bestPos, bp, nullptr);
    seekRaw(bestPos + 27 + bp.nseg + bp.bodyLen);
    return bestGranule;
}

} // namespace pm
