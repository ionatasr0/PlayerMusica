// PlayerMusica — leitor de bits (MSB primeiro) e tabelas Huffman genéricas.
#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

namespace pm {

// Lê bits MSB-primeiro de um buffer em memória. Ler além do fim devolve zeros
// e marca overrun().
class BitBuf {
public:
    BitBuf() = default;
    BitBuf(const uint8_t* d, size_t len) { reset(d, len); }
    void reset(const uint8_t* d, size_t len) { d_ = d; len_ = len; pos_ = 0; }

    uint32_t peek(int n) const {          // n <= 25
        size_t byte = pos_ >> 3;
        uint32_t v = 0;
        for (int i = 0; i < 4; i++) v = (v << 8) | (byte + i < len_ ? d_[byte + i] : 0);
        return (v << (pos_ & 7)) >> (32 - n);
    }
    void skip(int n) { pos_ += (size_t)n; }
    uint32_t get(int n) {                 // n <= 32
        if (n == 0) return 0;
        if (n > 25) { uint32_t hi = get(n - 16); return (hi << 16) | get(16); }
        uint32_t v = peek(n); pos_ += (size_t)n; return v;
    }
    int get1() { int v = (pos_ >> 3) < len_ ? (d_[pos_ >> 3] >> (7 - (pos_ & 7))) & 1 : 0; pos_++; return v; }
    void align() { pos_ = (pos_ + 7) & ~(size_t)7; }
    size_t pos() const { return pos_; }
    void setPos(size_t p) { pos_ = p; }
    size_t bitsLeft() const { return len_ * 8 > pos_ ? len_ * 8 - pos_ : 0; }
    bool overrun() const { return pos_ > len_ * 8; }
    const uint8_t* data() const { return d_; }
    size_t size() const { return len_; }

private:
    const uint8_t* d_ = nullptr;
    size_t len_ = 0, pos_ = 0;
};

// Leitor LSB-primeiro (Vorbis): o primeiro bit lido é o bit 0 do primeiro byte.
class BitBufLE {
public:
    BitBufLE() = default;
    BitBufLE(const uint8_t* d, size_t len) { reset(d, len); }
    void reset(const uint8_t* d, size_t len) { d_ = d; len_ = len; pos_ = 0; }
    uint32_t peek(int n) const {          // n <= 25; o 1º bit lido fica no bit 0
        size_t byte = pos_ >> 3;
        uint32_t v = 0;
        for (int i = 3; i >= 0; i--) v = (v << 8) | (byte + i < len_ ? d_[byte + i] : 0);
        v >>= (pos_ & 7);
        return n >= 32 ? v : v & ((1u << n) - 1);
    }
    void skip(int n) { pos_ += (size_t)n; }
    uint32_t get(int n) {
        if (n == 0) return 0;
        if (n > 24) { uint32_t lo = get(16); return lo | (get(n - 16) << 16); }
        uint32_t v = peek(n); pos_ += (size_t)n; return v;
    }
    int get1() { int v = (pos_ >> 3) < len_ ? (d_[pos_ >> 3] >> (pos_ & 7)) & 1 : 0; pos_++; return v; }
    size_t pos() const { return pos_; }
    size_t bitsLeft() const { return len_ * 8 > pos_ ? len_ * 8 - pos_ : 0; }
    bool overrun() const { return pos_ > len_ * 8; }

private:
    const uint8_t* d_ = nullptr;
    size_t len_ = 0, pos_ = 0;
};

// Tabela Huffman de vários níveis montada a partir de (código, comprimento, símbolo).
// Busca: peek(kRoot) → folha (símbolo, bits) ou ponteiro para subtabela.
class Huffman {
public:
    struct Code { uint32_t code; int len; int sym; };

    // lsbFirst: para leitores LSB-primeiro (o código continua escrito do 1º bit lido
    // para o último, como na norma; só o índice da tabela é espelhado).
    bool build(const std::vector<Code>& codes, int rootBits = 9, bool lsbFirst = false) {
        table_.clear();
        lsb_ = lsbFirst;
        root_ = rootBits;
        maxLen_ = 0;
        for (auto& c : codes) if (c.len > maxLen_) maxLen_ = c.len;
        if (codes.empty()) return false;
        buildLevel(codes, 0, root_);
        return true;
    }
    // Decodifica um símbolo; -1 se o código não existir.
    template <class R>
    int decode(R& br) const {
        int base = 0, bits = root_;
        for (;;) {
            const Entry& e = table_[base + br.peek(bits)];
            if (e.len >= 0) { br.skip(e.len); return e.sym; }
            if (e.len == kInvalid) { br.skip(1); return -1; }
            br.skip(bits);
            base = e.sym;
            bits = -e.len;
        }
    }
    int maxLen() const { return maxLen_; }

private:
    static constexpr int kInvalid = -1000;
    struct Entry { int32_t sym; int16_t len; };   // len >= 0: folha; len < 0: -bits da subtabela

    // Monta a tabela para os códigos cujo prefixo de `depth` bits já foi consumido.
    int buildLevel(const std::vector<Code>& codes, int depth, int bits) {
        int base = (int)table_.size();
        table_.resize(base + (1 << bits), Entry{0, (int16_t)kInvalid});
        std::vector<std::vector<Code>> sub;
        std::vector<int> subMax;
        for (auto& c : codes) {
            int rem = c.len - depth;
            if (rem <= 0) continue;
            uint64_t code = c.code & ((1ull << rem) - 1);
            if (rem <= bits) {
                if (lsb_) {
                    uint32_t r = rev((uint32_t)code, rem);
                    for (uint32_t i = 0; i < (1u << (bits - rem)); i++) table_[base + (r | (i << rem))] = Entry{c.sym, (int16_t)rem};
                } else {
                    uint32_t first = (uint32_t)(code << (bits - rem));
                    for (uint32_t i = 0; i < (1u << (bits - rem)); i++) table_[base + first + i] = Entry{c.sym, (int16_t)rem};
                }
            } else {
                uint32_t pre = (uint32_t)(code >> (rem - bits));
                if (lsb_) pre = rev(pre, bits);
                if (sub.empty()) { sub.resize((size_t)1 << bits); subMax.assign((size_t)1 << bits, 0); }
                sub[pre].push_back(c);
                if (rem - bits > subMax[pre]) subMax[pre] = rem - bits;
            }
        }
        for (size_t idx = 0; idx < sub.size(); idx++) {
            if (sub[idx].empty() || table_[base + idx].len != kInvalid) continue;
            int subBits = subMax[idx] < 8 ? subMax[idx] : 8;
            int child = buildLevel(sub[idx], depth + bits, subBits);
            table_[base + idx] = Entry{child, (int16_t)-subBits};
        }
        return base;
    }

    static uint32_t rev(uint32_t v, int n) {
        uint32_t r = 0;
        for (int i = 0; i < n; i++) { r = (r << 1) | (v & 1); v >>= 1; }
        return r;
    }

    std::vector<Entry> table_;
    int root_ = 9, maxLen_ = 0;
    bool lsb_ = false;
};

} // namespace pm
