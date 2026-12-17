// PlayerMusica — leitor de contêiner MP4/M4A (ISO BMFF), escrito do zero.
// Encontra a primeira faixa de áudio e monta a tabela de amostras (pacotes).
#pragma once
#include "../engine/Source.h"
#include <string>
#include <vector>

namespace pm {

class Mp4Demuxer {
public:
    bool open(Source* src, std::string* error);

    uint32_t codec = 0;                // fourcc da sample entry ('mp4a', 'alac', ...)
    int objectType = 0;                // esds objectTypeIndication (0x40 = áudio MPEG-4)
    std::vector<uint8_t> config;       // AudioSpecificConfig (esds) ou cookie do ALAC
    int channels = 0, sampleRate = 0, sampleSize = 0;
    uint32_t timescale = 0;            // da mídia
    int64_t mediaDuration = 0;         // soma do stts, em timescale
    // Edit list (gapless): pular `editSkip` amostras do início e tocar `editLength` (-1 = tudo).
    int64_t editSkip = 0, editLength = -1;

    struct Sample { int64_t offset; uint32_t size; };
    std::vector<Sample> samples;
    // Tempo de decodificação de cada amostra (em timescale), a partir do stts.
    int64_t sampleTime(size_t i) const;
    // Índice da amostra que contém o tempo t.
    size_t sampleAt(int64_t t) const;
    int64_t bitrate() const;

private:
    bool parseBoxes(int64_t start, int64_t end, int depth);
    bool parseTrak(int64_t start, int64_t end);
    bool parseStsd(int64_t start, int64_t end);
    void parseEsds(const std::vector<uint8_t>& b);
    void parseItunSmpb(int64_t start, int64_t end);

    Source* src_ = nullptr;
    uint32_t movieTimescale_ = 0;
    bool haveAudio_ = false;
    struct SttsRun { uint32_t count, delta; int64_t firstSample, firstTime; };
    std::vector<SttsRun> stts_;
    int64_t smpbSkip_ = -1, smpbLength_ = -1;

    // tabelas da faixa sendo lida
    struct Track {
        bool audio = false;
        uint32_t codec = 0, timescale = 0;
        int channels = 0, rate = 0, bits = 0, objectType = 0;
        std::vector<uint8_t> config;
        std::vector<uint32_t> sizes;
        uint32_t fixedSize = 0, count = 0;
        std::vector<int64_t> chunkOffsets;
        struct Stsc { uint32_t firstChunk, perChunk; };
        std::vector<Stsc> stsc;
        std::vector<std::pair<uint32_t, uint32_t>> stts;
        int64_t editMediaTime = -1, editDuration = -1;
    } t_;
};

} // namespace pm
