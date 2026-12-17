// PlayerMusica — decodificador de faixa (range coder) do Opus, RFC 6716 §4.1.
#pragma once
#include <cstdint>

namespace pm {

class RangeDecoder {
public:
    void init(const uint8_t* buf, uint32_t size) {
        buf_ = buf; storage = size; endOffs_ = 0; endWindow_ = 0; nendBits_ = 0;
        nbitsTotal = 32 + 1 - ((32 - 7) / 8) * 8;
        offs_ = 0;
        rng = 1u << 7;
        rem_ = readByte();
        val = rng - 1 - (rem_ >> 1);
        error = 0;
        normalize();
    }
    static int ilog(uint32_t x) { return x ? 32 - __builtin_clz(x) : 0; }

    unsigned decode(unsigned ft) {
        ext_ = rng / ft;
        unsigned s = val / ext_;
        return ft - (s + 1 < ft ? s + 1 : ft);
    }
    unsigned decodeBin(unsigned bits) {
        ext_ = rng >> bits;
        unsigned s = val / ext_;
        unsigned ft = 1u << bits;
        return ft - (s + 1 < ft ? s + 1 : ft);
    }
    void update(unsigned fl, unsigned fh, unsigned ft) {
        uint32_t s = ext_ * (ft - fh);
        val -= s;
        rng = fl > 0 ? ext_ * (fh - fl) : rng - s;
        normalize();
    }
    int bitLogp(unsigned logp) {
        uint32_t r = rng, d = val, s = r >> logp;
        int ret = d < s;
        if (!ret) val = d - s;
        rng = ret ? s : r - s;
        normalize();
        return ret;
    }
    int icdf(const uint8_t* icdf, unsigned ftb) {
        uint32_t s = rng, d = val, r = s >> ftb, t;
        int ret = -1;
        do { t = s; s = r * icdf[++ret]; } while (d < s);
        val = d - s;
        rng = t - s;
        normalize();
        return ret;
    }
    int icdf16(const uint16_t* icdf, unsigned ftb) {
        uint32_t s = rng, d = val, r = s >> ftb, t;
        int ret = -1;
        do { t = s; s = r * icdf[++ret]; } while (d < s);
        val = d - s;
        rng = t - s;
        normalize();
        return ret;
    }
    uint32_t decodeUint(uint32_t ft) {
        ft--;
        int ftb = ilog(ft);
        if (ftb > 8) {
            ftb -= 8;
            unsigned f = (unsigned)(ft >> ftb) + 1;
            unsigned s = decode(f);
            update(s, s + 1, f);
            uint32_t t = (uint32_t)s << ftb | bits(ftb);
            if (t <= ft) return t;
            error = 1;
            return ft;
        }
        ft++;
        unsigned s = decode(ft);
        update(s, s + 1, ft);
        return s;
    }
    uint32_t bits(unsigned n) {
        uint32_t window = endWindow_;
        int available = nendBits_;
        if ((unsigned)available < n) {
            do {
                window |= (uint32_t)readByteFromEnd() << available;
                available += 8;
            } while (available <= 32 - 8);
        }
        uint32_t ret = window & ((n >= 32 ? 0u : (1u << n)) - 1u);
        window = n >= 32 ? 0 : window >> n;
        available -= n;
        endWindow_ = window;
        nendBits_ = available;
        nbitsTotal += n;
        return ret;
    }
    int tell() const { return nbitsTotal - ilog(rng); }
    uint32_t tellFrac() const {
        static const unsigned correction[8] = {35733, 38967, 42495, 46340, 50535, 55109, 60097, 65535};
        uint32_t nbits = (uint32_t)nbitsTotal << 3;
        int l = ilog(rng);
        uint32_t r = rng >> (l - 16);
        unsigned b = (r >> 12) - 8;
        b += r > correction[b];
        l = (l << 3) + b;
        return nbits - l;
    }

    uint32_t storage = 0, rng = 0, val = 0;
    int nbitsTotal = 0, error = 0;

private:
    int readByte() { return offs_ < storage ? buf_[offs_++] : 0; }
    int readByteFromEnd() { return endOffs_ < storage ? buf_[storage - ++endOffs_] : 0; }
    void normalize() {
        while (rng <= (1u << 23)) {
            nbitsTotal += 8;
            rng <<= 8;
            int sym = rem_;
            rem_ = readByte();
            sym = (sym << 8 | rem_) >> 1;
            val = ((val << 8) + (255 & ~sym)) & ((1u << 31) - 1);
        }
    }
    const uint8_t* buf_ = nullptr;
    uint32_t endOffs_ = 0, endWindow_ = 0, offs_ = 0, ext_ = 0;
    int nendBits_ = 0, rem_ = 0;
};

} // namespace pm
