// PlayerMusica — decoder Vorbis I (em Ogg ou WebM/Matroska), escrito do zero a partir da especificação.
#pragma once
#include "../engine/Decoder.h"
#include "../dsp/Bits.h"
#include "../dsp/Mdct.h"
#include "OggAudioDecoder.h"
#include <array>
#include <cstring>

namespace pm {

class VorbisDecoder final : public OggAudioDecoder {
public:
    bool open(Source* src, std::string* error) override;

    // Usado pelo detector: confere se o primeiro pacote é cabeçalho Vorbis.
    static bool isVorbisHeader(const std::vector<uint8_t>& p) { return p.size() >= 7 && p[0] == 1 && memcmp(&p[1], "vorbis", 6) == 0; }

private:
    struct Codebook {
        int dims = 0, entries = 0;
        Huffman huff;
        std::vector<float> values;     // entries × dims (se tem lookup)
        bool scalarOnly = true;
    };
    struct Floor1 {
        int partitions = 0;
        std::vector<int> partClass;
        int classDims[16] = {}, classSub[16] = {}, classMaster[16] = {};
        int subBooks[16][8] = {};
        int multiplier = 1, values = 0;
        std::vector<int> x, sortIdx, lowN, highN;
    };
    struct Residue {
        int type = 0, begin = 0, end = 0, partSize = 0, classifications = 0, classbook = 0;
        std::vector<std::array<int, 8>> books;   // [classe][passo], -1 = nenhum
    };
    struct Mapping {
        int submaps = 1;
        std::vector<int> mag, ang;
        std::vector<int> mux;
        int floorOf[16] = {}, residueOf[16] = {};
    };
    struct Mode { int blockflag = 0, mapping = 0; };

    bool parseSetup(const std::vector<uint8_t>& p, std::string* error);
    int decodeScalar(BitBufLE& br, const Codebook& cb) const { return cb.huff.decode(br); }
    bool decodeFloor1(BitBufLE& br, const Floor1& f, int* y) const;
    void renderFloor1(const Floor1& f, int* y, int n2, float* out) const;
    void decodeResidue(BitBufLE& br, const Residue& r, int n2, const std::vector<int>& chans, const bool* dnd);
    void decodeAudioPacket(const std::vector<uint8_t>& pkt) override { decodePacket(pkt); }
    void resetCodec() override { prevN_ = 0; }
    bool decodePacket(const std::vector<uint8_t>& pkt);
    int packetBlockSize(const std::vector<uint8_t>& pkt) const;   // 0 se não for pacote de áudio
    void scanReset() override { scanPrevBs_ = 0; }
    int64_t scanFrame(const std::vector<uint8_t>& head) override {
        int bs = packetBlockSize(head);
        if (bs == 0) return 0;
        int64_t n = scanPrevBs_ ? (scanPrevBs_ + bs) / 4 : 0;
        scanPrevBs_ = bs;
        return n;
    }
    int scanPrevBs_ = 0;

    Source* src_ = nullptr;
    int bs_[2] = {0, 0};
    std::vector<Codebook> books_;
    std::vector<Floor1> floors_;
    std::vector<Residue> residues_;
    std::vector<Mapping> maps_;
    std::vector<Mode> modes_;
    int modeBits_ = 0;
    Imdct imdct_[2];
    std::vector<float> slope_[2];

    // estado de síntese
    std::vector<std::vector<float>> spec_, pcm_, prevRight_;
    int prevN_ = 0;                   // 0 = sem bloco anterior
    std::vector<float> floorBuf_;
    std::vector<float> resBig_;
    std::vector<std::vector<int>> cls_;

};

} // namespace pm
