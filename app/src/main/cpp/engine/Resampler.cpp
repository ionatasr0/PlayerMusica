#include "Resampler.h"
#include <cmath>
#include <algorithm>

namespace pm {

namespace {
double besselI0(double x) {
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 30; k++) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
    }
    return sum;
}
} // namespace

void Resampler::configure(int inRate, int outRate) {
    if (inRate == inRate_ && outRate == outRate_ && !table_.empty()) { reset(); return; }
    inRate_ = inRate; outRate_ = outRate;
    if (passthrough()) { reset(); return; }
    fifo_.reserve(2 * (2048 + 2 * kHalf));
    const double cutoff = std::min(1.0, (double)outRate / inRate) * 0.94;
    const double beta = 8.6;
    const double windowNorm = besselI0(beta);
    const int taps = 2 * kHalf;
    table_.assign((size_t)(kPhases + 1) * taps, 0.f);
    for (int p = 0; p <= kPhases; p++) {
        double frac = (double)p / kPhases;
        double norm = 0;
        for (int t = 0; t < taps; t++) {
            // distância entre a amostra (t - kHalf + 1) e a posição fracionária
            double x = (t - kHalf + 1) - frac;
            double s = x == 0 ? 1.0 : std::sin(M_PI * x * cutoff) / (M_PI * x * cutoff);
            double r = x / kHalf;
            double w = std::fabs(r) >= 1.0 ? 0.0 : besselI0(beta * std::sqrt(1.0 - r * r)) / windowNorm;
            double v = s * w;
            table_[(size_t)p * taps + t] = (float)v;
            norm += v;
        }
        for (int t = 0; t < taps; t++) table_[(size_t)p * taps + t] /= (float)norm;  // ganho DC = 1
    }
    reset();
}

void Resampler::reset() {
    fifo_.assign((size_t)(kHalf - 1) * 2, 0.f);   // histórico inicial em silêncio
    phase_ = int64_t(kHalf - 1) * outRate_;
}

void Resampler::process(const float* in, int frames, std::vector<float>& out) {
    if (frames <= 0) return;
    if (passthrough()) { out.insert(out.end(), in, in + (size_t)frames * 2); return; }
    fifo_.insert(fifo_.end(), in, in + (size_t)frames * 2);
    const int have = (int)(fifo_.size() / 2);
    const int taps = 2 * kHalf;
    while (true) {
        int ip = (int)(phase_ / outRate_);
        if (ip + kHalf >= have) break;
        double frac = double(phase_ % outRate_) / outRate_;
        double fp = frac * kPhases;
        int ph = (int)fp;
        float a = (float)(fp - ph);
        const float* c0 = &table_[(size_t)ph * taps];
        const float* c1 = c0 + taps;
        const float* s = &fifo_[(size_t)(ip - kHalf + 1) * 2];
        float l = 0.f, r = 0.f;
        for (int t = 0; t < taps; t++) {
            float c = c0[t] + (c1[t] - c0[t]) * a;
            l += s[t * 2] * c;
            r += s[t * 2 + 1] * c;
        }
        out.push_back(l);
        out.push_back(r);
        phase_ += inRate_;
    }
    // descarta entrada já consumida, mantendo o histórico necessário
    int drop = std::min(have, int(phase_ / outRate_) - (kHalf - 1));
    if (drop > 0) {
        fifo_.erase(fifo_.begin(), fifo_.begin() + (size_t)drop * 2);
        phase_ -= int64_t(drop) * outRate_;
    }
}

int Resampler::delayedFrames() const {
    if (passthrough()) return 0;
    const int64_t left = int64_t(fifo_.size() / 2) * outRate_ - phase_;
    return left > 0 ? int((left + inRate_ - 1) / inRate_) : 0;
}

void Resampler::drain(std::vector<float>& out) {
    if (passthrough()) return;
    // Apenas o contexto à direita. Não inserir um quadro adicional de áudio.
    const float zeros[kHalf * 2] = {};
    process(zeros, kHalf, out);
    reset();
}

} // namespace pm
