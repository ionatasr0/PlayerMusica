// PlayerMusica — resampler próprio: sinc polifásico com janela Kaiser (32 taps),
// interpolação linear entre fases. Estéreo.
#pragma once
#include <vector>

namespace pm {

class Resampler {
public:
    void configure(int inRate, int outRate);
    bool passthrough() const { return inRate_ == outRate_; }
    int inRate() const { return inRate_; }
    // Entrega frames de entrada e produz saída em `out` (cresce conforme preciso).
    void process(const float* in, int frames, std::vector<float>& out);
    // Esvazia o "lookahead" do filtro (fim de stream sem próxima faixa compatível).
    void drain(std::vector<float>& out);
    void reset();

private:
    static constexpr int kHalf = 16;       // metade dos taps
    static constexpr int kPhases = 256;
    int inRate_ = 0, outRate_ = 0;
    double step_ = 1.0;                    // frames de entrada por frame de saída
    double pos_ = 0.0;                     // posição relativa ao início de fifo_
    std::vector<float> fifo_;              // estéreo intercalado
    std::vector<float> table_;             // [fase][2*kHalf + 1]
};

} // namespace pm
