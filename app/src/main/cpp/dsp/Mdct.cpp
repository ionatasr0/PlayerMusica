#include "Mdct.h"
#include <cmath>

namespace pm {

void Fft::init(int n) {
    n_ = n;
    factors_.clear();
    int p = 4, rem = n;
    // fatora: 4 primeiro, depois 2, 3, 5, ...
    while (rem > 1) {
        while (rem % p) {
            switch (p) { case 4: p = 2; break; case 2: p = 3; break; default: p += 2; }
            if (p * p > rem) p = rem;
        }
        rem /= p;
        factors_.push_back(p);
        factors_.push_back(rem);
    }
    tw_.resize(n);
    for (int i = 0; i < n; i++) {
        double a = -2.0 * M_PI * i / n;
        tw_[i] = cpx((float)cos(a), (float)sin(a));
    }
}

void Fft::forward(const cpx* in, cpx* out) const {
    if (n_ == 1) { out[0] = in[0]; return; }
    work(out, in, 1, factors_.data());
}

void Fft::work(cpx* out, const cpx* in, int fstride, const int* factors) const {
    const int p = factors[0], m = factors[1];
    cpx* const beg = out;
    cpx* const end = out + p * m;
    if (m == 1) {
        do { *out = *in; in += fstride; } while (++out != end);
    } else {
        do { work(out, in, fstride * p, factors + 2); in += fstride; } while ((out += m) != end);
    }
    out = beg;
    const cpx* tw = tw_.data();
    switch (p) {
    case 2:
        for (int u = 0; u < m; u++) {
            cpx t = out[u + m] * tw[u * fstride];
            out[u + m] = out[u] - t;
            out[u] += t;
        }
        break;
    case 4:
        for (int k = 0; k < m; k++) {
            cpx s0 = out[k + m] * tw[k * fstride];
            cpx s1 = out[k + 2 * m] * tw[2 * k * fstride];
            cpx s2 = out[k + 3 * m] * tw[3 * k * fstride];
            cpx s5 = out[k] - s1;
            out[k] += s1;
            cpx s3 = s0 + s2, s4 = s0 - s2;
            out[k + 2 * m] = out[k] - s3;
            out[k] += s3;
            out[k + m] = cpx(s5.real() + s4.imag(), s5.imag() - s4.real());
            out[k + 3 * m] = cpx(s5.real() - s4.imag(), s5.imag() + s4.real());
        }
        break;
    case 3: {
        const float epi3 = tw[fstride * m].imag();   // -sin(2π/3)
        for (int k = 0; k < m; k++) {
            cpx s1 = out[k + m] * tw[k * fstride];
            cpx s2 = out[k + 2 * m] * tw[2 * k * fstride];
            cpx s3 = s1 + s2, s0 = s1 - s2;
            cpx a = out[k] - 0.5f * s3;
            out[k] += s3;
            cpx b(-s0.imag() * epi3, s0.real() * epi3);
            out[k + m] = a + b;
            out[k + 2 * m] = a - b;
        }
        break;
    }
    default: {
        cpx scratch[16];
        std::vector<cpx> big;
        cpx* s = scratch;
        if (p > 16) { big.resize(p); s = big.data(); }
        for (int u = 0; u < m; u++) {
            for (int q = 0, k = u; q < p; q++, k += m) s[q] = out[k];
            for (int q1 = 0, k = u; q1 < p; q1++, k += m) {
                int twidx = 0;
                cpx acc = s[0];
                for (int q = 1; q < p; q++) {
                    twidx += fstride * k;
                    if (twidx >= n_) twidx -= n_;
                    acc += s[q] * tw[twidx];
                }
                out[k] = acc;
            }
        }
    }
    }
}

// IMDCT = DCT-IV de tamanho M = N/2 (c[m]) estendida pelas simetrias:
//   y[n] = c[n + M/2]           n <  M/2
//   y[n] = -c[3M/2 - 1 - n]     M/2 <= n < 3M/2
//   y[n] = -c[n - 3M/2]         n >= 3M/2
// A DCT-IV sai de uma FFT complexa de M/2 pontos com pré e pós-rotação.
void Imdct::init(int n, double scale) {
    n_ = n;
    const int m = n / 2, h = n / 4;
    fft_.init(h);
    pre_.resize(h);
    post_.resize(h);
    for (int j = 0; j < h; j++) {
        pre_[j] = std::polar((float)scale, (float)(-M_PI * (j + 0.25) / m));
        post_[j] = std::polar(1.0f, (float)(-M_PI * j / m));
    }
    z_.resize(h);
    t_.resize(h);
    c_.resize(m);
}

void Imdct::dct4(const float* in) const {
    const int m = n_ / 2, h = n_ / 4;
    cpx* z = z_.data();
    for (int j = 0; j < h; j++) z[j] = cpx(in[2 * j], in[m - 1 - 2 * j]) * pre_[j];
    cpx* t = t_.data();
    fft_.forward(z, t);
    float* c = c_.data();
    for (int p = 0; p < h; p++) {
        cpx v = t[p] * post_[p];
        c[2 * p] = v.real();
        c[m - 1 - 2 * p] = -v.imag();
    }
}

void Imdct::half(const float* in, float* out) const {
    dct4(in);
    const int m = n_ / 2;
    const float* c = c_.data();
    for (int i = 0; i < m; i++) out[i] = -c[m - 1 - i];
}

void Imdct::full(const float* in, float* out) const {
    dct4(in);
    const int m = n_ / 2, q = m / 2;
    const float* c = c_.data();
    for (int i = 0; i < q; i++) out[i] = c[i + q];
    for (int i = 0; i < m; i++) out[q + i] = -c[m - 1 - i];
    for (int i = 0; i < q; i++) out[q + m + i] = -c[i];
}

} // namespace pm
