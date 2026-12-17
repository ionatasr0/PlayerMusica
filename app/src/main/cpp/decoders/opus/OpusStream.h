// PlayerMusica — decodificador de um fluxo Opus (RFC 6716 §3 e §4): pacote, modos SILK/híbrido/CELT,
// redundância e transições. Saída sempre a 48 kHz, em float.
#pragma once
#include "Celt.h"
#include "Silk.h"
#include <cstdint>

namespace pm {

class OpusStream {
public:
    void init(int channels);            // 1 ou 2 canais de saída
    void reset();
    // Decodifica um pacote. `selfDelimited` para fluxos internos de multistream.
    // Devolve amostras por canal (ou <0 em erro). `consumed` recebe os bytes do pacote.
    int decode(const uint8_t* data, int len, bool selfDelimited, float* pcm, int maxFrames, int* consumed);
    // Ocultação de perda: produz `frames` amostras a partir do estado.
    int conceal(float* pcm, int frames);

    // Utilitários de pacote
    static int samplesPerFrame(uint8_t toc) {
        if (toc & 0x80) return (48000 << ((toc >> 3) & 3)) / 400;
        if ((toc & 0x60) == 0x60) return (toc & 0x08) ? 960 : 480;
        int a = (toc >> 3) & 3;
        return a == 3 ? 2880 : (48000 << a) / 100;
    }
    // Analisa o pacote; devolve nº de quadros ou <0. sizes[48], offsets relativos a data.
    static int parse(const uint8_t* data, int len, bool selfDelimited, int* frameOffs, int16_t* sizes, int* packetLen);

private:
    enum { MODE_SILK = 1000, MODE_HYBRID = 1001, MODE_CELT = 1002 };
    int decodeFrame(const uint8_t* data, int len, float* pcm, int frameSize);
    void smoothFade(const float* in1, const float* in2, float* out, int overlap);

    CeltDecoder celt_;
    SilkDecoder silk_;
    int channels_ = 2;
    int mode_ = 0, prevMode_ = 0, bandwidth_ = 0, frameSize_ = 960, streamChannels_ = 2;
    bool prevRedundancy_ = false;
    int celtEnd_ = 21;
};

} // namespace pm
