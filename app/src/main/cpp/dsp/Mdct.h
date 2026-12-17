// PlayerMusica — FFT complexa de raiz mista e IMDCT, escritas do zero.
// Usadas pelos decoders de transformada (AAC, Vorbis, Opus/CELT, WMA).
#pragma once
#include <vector>
#include <complex>

namespace pm {

using cpx = std::complex<float>;

// FFT direta (e^{-2πi nk/N}), sem normalização. N com fatores 2, 3, 4, 5 (e
// qualquer outro primo, pela borboleta genérica).
class Fft {
public:
    explicit Fft(int n = 0) { if (n) init(n); }
    void init(int n);
    int size() const { return n_; }
    // out != in
    void forward(const cpx* in, cpx* out) const;

private:
    void work(cpx* out, const cpx* in, int fstride, const int* factors) const;
    int n_ = 0;
    std::vector<int> factors_;   // pares (raiz, m)
    std::vector<cpx> tw_;
};

// IMDCT de N amostras a partir de N/2 coeficientes:
//   y[n] = scale · Σ_k X[k] · cos(2π/N · (n + 1/2 + N/4) · (k + 1/2)),  n = 0..N-1
// N precisa ser múltiplo de 4 (N/4 vai para a FFT).
class Imdct {
public:
    explicit Imdct(int n = 0, double scale = 1.0) { if (n) init(n, scale); }
    void init(int n, double scale = 1.0);
    int size() const { return n_; }
    // Saída completa: N amostras.
    void full(const float* in, float* out) const;
    // Só a metade central (N/2 amostras, y[N/4 .. 3N/4)), que contém toda a informação.
    void half(const float* in, float* out) const;

private:
    int n_ = 0;
    void dct4(const float* in) const;
    Fft fft_;
    std::vector<cpx> pre_, post_;
    mutable std::vector<cpx> z_, t_;
    mutable std::vector<float> c_;
};

} // namespace pm
