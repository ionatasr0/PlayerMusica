// PlayerMusica — decodificador SILK (camada de voz do Opus, RFC 6716 §4.2).
#pragma once
#include "RangeDecoder.h"
#include <cstdint>

namespace pm {

class SilkDecoder {
public:
    SilkDecoder();
    ~SilkDecoder();
    void reset();
    // Decodifica um quadro SILK de 10 ou 20 ms (pacotes de 40/60 ms chamam várias vezes).
    // lostFlag: 0 = normal, 1 = perdido. newPacket: 1 na 1ª chamada do pacote Opus.
    // Saída: int16 a 48 kHz, intercalada em `apiChannels`. Retorna 0 ou <0 em erro.
    int decode(RangeDecoder& ec, int lostFlag, int newPacket, int internalChannels, int internalRate,
               int payloadMs, int apiChannels, int16_t* out, int* nSamplesOut);

private:
    struct State;
    State* s_;
};

} // namespace pm
