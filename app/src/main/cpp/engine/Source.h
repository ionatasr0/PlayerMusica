// PlayerMusica — motor de áudio próprio.
// Fonte de bytes com buffer, lida a partir de um file descriptor (pread).
#pragma once
#include <cstdint>
#include <algorithm>
#include <cstring>
#include <unistd.h>
#include <sys/stat.h>
#include <vector>

namespace pm {

class Source {
public:
    virtual ~Source() = default;
    // Lê até n bytes; devolve quantos foram lidos (0 = fim).
    virtual int64_t read(void* dst, int64_t n) = 0;
    virtual bool seek(int64_t pos) = 0;
    virtual int64_t tell() const = 0;
    virtual int64_t size() const = 0;

    bool readFully(void* dst, int64_t n) { return read(dst, n) == n; }
    bool skip(int64_t n) { return seek(tell() + n); }
    int readU8() { uint8_t b; return read(&b, 1) == 1 ? b : -1; }
    uint32_t readBE32(bool* ok = nullptr) {
        uint8_t b[4]; bool r = readFully(b, 4); if (ok) *ok = r;
        return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
    }
    uint32_t readLE32(bool* ok = nullptr) {
        uint8_t b[4]; bool r = readFully(b, 4); if (ok) *ok = r;
        return (uint32_t)b[3] << 24 | (uint32_t)b[2] << 16 | (uint32_t)b[1] << 8 | b[0];
    }
    uint16_t readLE16(bool* ok = nullptr) {
        uint8_t b[2]; bool r = readFully(b, 2); if (ok) *ok = r;
        return (uint16_t)(b[1] << 8 | b[0]);
    }
};

// Fonte sobre fd com buffer de leitura de 64 KiB. Usa pread, então o offset
// do fd não importa e o fd pode ser compartilhado com segurança.
class FdSource final : public Source {
public:
    explicit FdSource(int fd, bool ownsFd = true) : fd_(fd), owns_(ownsFd), buf_(kBufSize) {
        struct stat st{};
        size_ = (fstat(fd, &st) == 0) ? (int64_t)st.st_size : -1;
    }
    ~FdSource() override { if (owns_ && fd_ >= 0) close(fd_); }

    int64_t read(void* dst, int64_t n) override {
        auto* out = static_cast<uint8_t*>(dst);
        int64_t done = 0;
        while (done < n) {
            if (pos_ >= bufStart_ && pos_ < bufStart_ + bufLen_) {
                int64_t off = pos_ - bufStart_;
                int64_t take = std::min<int64_t>(bufLen_ - off, n - done);
                memcpy(out + done, buf_.data() + off, (size_t)take);
                done += take; pos_ += take;
                continue;
            }
            // Leituras grandes vão direto, sem passar pelo buffer.
            if (n - done >= (int64_t)kBufSize) {
                ssize_t r = pread(fd_, out + done, (size_t)(n - done), pos_);
                if (r <= 0) break;
                done += r; pos_ += r;
                continue;
            }
            ssize_t r = pread(fd_, buf_.data(), kBufSize, pos_);
            if (r <= 0) { bufLen_ = 0; break; }
            bufStart_ = pos_; bufLen_ = r;
        }
        return done;
    }
    bool seek(int64_t pos) override {
        if (pos < 0) return false;
        pos_ = pos; return true;
    }
    int64_t tell() const override { return pos_; }
    int64_t size() const override { return size_; }

private:
    static constexpr size_t kBufSize = 64 * 1024;
    int fd_;
    bool owns_;
    std::vector<uint8_t> buf_;
    int64_t bufStart_ = 0, bufLen_ = 0, pos_ = 0, size_ = -1;
};

} // namespace pm
