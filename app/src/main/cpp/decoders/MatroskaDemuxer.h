// PlayerMusica — leitor de contêiner Matroska/WebM (EBML), escrito do zero.
// Escolhe a 1ª faixa de áudio com codec conhecido (Opus ou Vorbis), indexa os
// clusters na abertura (funciona sem Cues e com clusters de tamanho
// desconhecido, como os gravados por navegadores) e entrega os quadros em ordem.
#pragma once
#include "../engine/Source.h"
#include <algorithm>
#include <climits>
#include <deque>
#include <string>
#include <vector>

namespace pm {

class MatroskaDemuxer {
public:
    enum class Codec { Unknown, Opus, Vorbis };
    static constexpr int64_t kNoPts = INT64_MIN;
    static bool isMatroska(const uint8_t* b) { return b[0] == 0x1A && b[1] == 0x45 && b[2] == 0xDF && b[3] == 0xA3; }

    bool open(Source* src, std::string* error);

    Codec codec = Codec::Unknown;
    std::string docType;             // "webm" ou "matroska"
    const char* containerName() const { return docType == "webm" ? "WebM" : "MKA"; }
    std::string codecId;
    std::vector<uint8_t> codecPrivate;
    double sampleRate = 0;
    int channels = 0;
    int64_t codecDelayNs = 0, seekPreRollNs = 0;
    double durationNs = -1;          // do elemento Info, se houver

    struct Packet {
        std::vector<uint8_t> data;
        int64_t ptsNs = kNoPts;      // só o 1º quadro de cada bloco tem tempo
        int64_t discardNs = 0;       // DiscardPadding (aplica-se ao último quadro do bloco)
        bool eos = false;            // último quadro da faixa
    };
    bool next(Packet& p);
    void rewind();                   // volta ao 1º cluster
    // Vai ao último cluster que começa em tempo <= t; devolve o índice dele.
    size_t seekNs(int64_t t);
    void seekCluster(size_t idx) { queue_.clear(); nextCluster_ = std::min(idx, clusters_.size()); }
    size_t clusterCount() const { return clusters_.size(); }
    // Primeiros bytes (até headBytes) de cada quadro da faixa no cluster idx, em ordem.
    void frameHeads(size_t idx, size_t headBytes, std::vector<std::vector<uint8_t>>& out);
    // Últimos n quadros da faixa (para calcular a duração exata).
    std::vector<Packet> tail(int n);

private:
    struct Cluster { int64_t tsNs = 0, dataStart = 0, dataEnd = 0; };
    // Cabeçalho de elemento em pos: id (com marcador), tamanho (-1 = desconhecido), bytes do cabeçalho.
    bool readHeader(int64_t pos, uint32_t& id, int64_t& size, int& hlen);
    bool readVint(int64_t& value, int& len, bool keepMarker);
    uint64_t readUInt(int64_t pos, int64_t size);
    double readFloat(int64_t pos, int64_t size);
    std::string readString(int64_t pos, int64_t size);
    void parseInfo(int64_t pos, int64_t end);
    void parseTracks(int64_t pos, int64_t end);
    // Percorre um cluster de tamanho desconhecido: devolve onde ele termina.
    int64_t scanUnknownCluster(int64_t pos, int64_t limit, int64_t* tsNs);
    // Lê todos os quadros da nossa faixa num cluster.
    // headLimit > 0: lê só os primeiros headLimit bytes de cada quadro.
    void readCluster(size_t idx, std::deque<Packet>& out, size_t headLimit = 0);
    void parseBlock(int64_t pos, int64_t size, int64_t clusterTs, int64_t discardNs, std::deque<Packet>& out,
                    size_t headLimit);

    Source* src_ = nullptr;
    int64_t fileSize_ = 0;
    int64_t timecodeScale_ = 1000000;
    uint64_t trackNumber_ = 0;
    std::vector<uint8_t> stripPrefix_;   // compressão "header stripping"
    std::vector<Cluster> clusters_;
    size_t nextCluster_ = 0;
    std::deque<Packet> queue_;
};

} // namespace pm
