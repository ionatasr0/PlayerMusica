// PlayerMusica — decoder Vorbis I (dentro de Ogg), escrito do zero a partir da especificação.
#pragma once
#include "../engine/Decoder.h"
#include "../dsp/Bits.h"
#include "../dsp/Mdct.h"
#include "OggDemuxer.h"
#include <array>
#include <cstring>

namespace pm {

class VorbisDecoder final : public Decoder {
public:
    bool open(Source* src, std::string* error) override;
    int read(float* out, int maxFrames) override;
    bool seek(int64_t frame) override;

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
    // Decodifica um pacote de áudio; acrescenta as amostras prontas em pend_.
    bool decodePacket(const std::vector<uint8_t>& pkt);
    bool pump();                      // lê e decodifica o próximo pacote; false no fim
    void restart(bool fromStart, int64_t target);

    Source* src_ = nullptr;
    OggDemuxer ogg_;
    int64_t dataStart_ = 0, origin_ = 0, total_ = 0;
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

    // saída e linha do tempo (em granule)
    std::vector<float> pend_;        // amostras intercaladas prontas
    size_t pendPos_ = 0;             // frames já entregues de pend_
    bool anchored_ = false, atStart_ = true, eos_ = false;
    int64_t pendStart_ = 0;          // granule do 1º frame de pend_ (após ancorar)
    int64_t discardUntil_ = 0;
};

} // namespace pm
