// PlayerMusica — leitor de contêiner ASF (Advanced Systems Format), escrito do zero a
// partir da especificação pública. Entrega objetos de mídia do 1º fluxo de áudio.
#pragma once
#include "../engine/Source.h"
#include <string>
#include <vector>

namespace pm {

class AsfDemuxer {
public:
    bool open(Source* src, std::string* error);

    // Formato do fluxo de áudio (WAVEFORMATEX)
    int formatTag = 0, channels = 0, sampleRate = 0, avgBytesPerSec = 0, blockAlign = 0, bitsPerSample = 0;
    std::vector<uint8_t> extradata;
    int64_t playDuration100ns = 0;   // duração (inclui o preroll)
    int64_t prerollMs = 0;
    int64_t packetCount = 0;

    struct Object {
        std::vector<uint8_t> data;
        int64_t timeMs = 0;          // tempo de apresentação (já sem o preroll)
    };
    // Próximo objeto de mídia completo do fluxo de áudio; false no fim.
    bool next(Object& o);
    // Posiciona no pacote cujo 1º objeto começa em tempo <= targetMs (bisseção). Devolve esse tempo.
    int64_t seekTime(int64_t targetMs);
    void rewind() { seekPacket(0); }

private:
    bool readPacket(int64_t index);               // lê e separa as cargas do pacote
    void seekPacket(int64_t index);
    int64_t firstObjectTime(int64_t index);       // tempo do 1º objeto que começa no pacote (-1 se nenhum)

    struct Payload { int stream; uint32_t objNum, offset, objSize; int64_t time; std::vector<uint8_t> data; bool whole; };
    Source* src_ = nullptr;
    int stream_ = -1;
    int64_t dataStart_ = 0, packetSize_ = 0, curPacket_ = 0;
    std::vector<Payload> payloads_;
    size_t payloadPos_ = 0;
    // objeto em montagem
    std::vector<uint8_t> asm_;
    uint32_t asmSize_ = 0, asmObj_ = 0;
    int64_t asmTime_ = 0;
    bool asmActive_ = false;
    // dispersão de áudio (span > 1)
    int span_ = 1, virtPacketLen_ = 0, virtChunkLen_ = 0;
};

} // namespace pm
