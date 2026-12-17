#include "VorbisDecoder.h"
#include <algorithm>
#include <cmath>

namespace pm {

#include "vorbis_tables.inc"

// Ordem de canais Vorbis → ordem WAV (FL FR FC LFE BL BR ... SL SR)
static const int8_t kVorbisToWav[9][8] = {
    {}, {0}, {0, 1}, {0, 2, 1}, {0, 1, 2, 3}, {0, 2, 1, 3, 4},
    {0, 2, 1, 4, 5, 3}, {0, 2, 1, 5, 6, 4, 3}, {0, 2, 1, 6, 7, 4, 5, 3}};

static int ilog(uint32_t v) { int r = 0; while (v) { r++; v >>= 1; } return r; }

static float float32Unpack(uint32_t x) {
    double m = x & 0x1fffff;
    int e = (int)((x & 0x7fe00000u) >> 21);
    if (x & 0x80000000u) m = -m;
    return (float)std::ldexp(m, e - 788);
}

static int lookup1Values(int entries, int dims) {
    int r = (int)std::floor(std::exp(std::log((double)entries) / dims));
    while (std::pow(r + 1.0, dims) <= entries) r++;
    while (r > 0 && std::pow((double)r, dims) > entries) r--;
    return r;
}

bool VorbisDecoder::open(Source* src, std::string* error) {
    src_ = src;
    if (!ogg_.open(src, error)) return false;
    OggDemuxer::Packet p;
    std::vector<uint8_t> hdr[3];
    for (int i = 0; i < 3; i++) {
        if (!ogg_.next(p)) { *error = "Vorbis: cabeçalhos incompletos"; return false; }
        hdr[i] = std::move(p.data);
        if (hdr[i].size() < 7 || hdr[i][0] != 2 * i + 1 || memcmp(&hdr[i][1], "vorbis", 6) != 0) {
            *error = i == 0 ? "Ogg sem Vorbis" : "Vorbis: cabeçalho inválido";
            return false;
        }
    }
    const auto& id = hdr[0];
    if (id.size() < 30) { *error = "Vorbis: identificação curta"; return false; }
    BitBufLE br(id.data() + 7, id.size() - 7);
    uint32_t version = br.get(32);
    int channels = (int)br.get(8);
    uint32_t rate = br.get(32);
    br.get(32);
    int nominal = (int)br.get(32);
    br.get(32);
    bs_[0] = 1 << br.get(4);
    bs_[1] = 1 << br.get(4);
    if (version != 0 || channels < 1 || rate == 0 || bs_[0] < 64 || bs_[1] > 8192 || bs_[0] > bs_[1]) {
        *error = "Vorbis: parâmetros inválidos";
        return false;
    }
    info_.channels = channels;
    info_.sampleRate = (int)rate;
    info_.codec = "Vorbis";
    if (!parseSetup(hdr[2], error)) return false;

    dataStart_ = ogg_.pageOffset();
    // o 1º pacote de áudio começa numa página nova: o próximo pacote lido sai de lá
    for (int b = 0; b < 2; b++) {
        imdct_[b].init(bs_[b], 1.0);
        int n = bs_[b] / 2;
        slope_[b].resize(n);
        for (int i = 0; i < n; i++) {
            double s = std::sin((i + 0.5) / n * M_PI / 2);
            slope_[b][i] = (float)std::sin(M_PI / 2 * s * s);
        }
    }
    spec_.assign(channels, std::vector<float>(bs_[1] / 2));
    pcm_.assign(channels, std::vector<float>(bs_[1]));
    prevRight_.assign(channels, std::vector<float>(bs_[1] / 2));
    floorBuf_.resize(bs_[1] / 2);

    // duração pelo granule da última página
    int64_t last = ogg_.lastGranule();
    // fixa a origem decodificando até a primeira âncora
    restart(true, 0);
    // o início real dos dados é onde está a primeira página de áudio
    while (!anchored_ && pump()) {}
    origin_ = anchored_ ? std::max<int64_t>(0, pendStart_) : 0;
    total_ = last > origin_ ? last - origin_ : 0;
    info_.totalFrames = total_;
    info_.bitrateKbps = nominal > 0 ? nominal / 1000 : 0;
    if (info_.bitrateKbps == 0 && total_ > 0) info_.bitrateKbps = (int)(src->size() * 8 * rate / total_ / 1000);
    return true;
}

bool VorbisDecoder::parseSetup(const std::vector<uint8_t>& p, std::string* error) {
    BitBufLE br(p.data() + 7, p.size() - 7);
    auto fail = [&](const char* m) { *error = std::string("Vorbis: ") + m; return false; };
    const int channels = info_.channels;

    // livros de código
    int nbooks = (int)br.get(8) + 1;
    books_.resize(nbooks);
    for (auto& cb : books_) {
        if (br.get(24) != 0x564342) return fail("sincronismo de codebook");
        cb.dims = (int)br.get(16);
        cb.entries = (int)br.get(24);
        if (cb.dims == 0 && cb.entries) return fail("codebook sem dimensão");
        std::vector<int> len(cb.entries, 0);
        if (br.get1()) {                               // ordenado
            int cur = (int)br.get(5) + 1, i = 0;
            while (i < cb.entries) {
                int num = (int)br.get(ilog(cb.entries - i));
                if (i + num > cb.entries) return fail("codebook ordenado");
                for (int k = 0; k < num; k++) len[i + k] = cur;
                i += num; cur++;
                if (br.overrun()) return fail("fim inesperado");
            }
        } else {
            bool sparse = br.get1();
            for (int i = 0; i < cb.entries; i++) {
                if (sparse && !br.get1()) { len[i] = 0; continue; }
                len[i] = (int)br.get(5) + 1;
            }
        }
        if (br.overrun()) return fail("fim inesperado nos codebooks");
        // atribuição de códigos (menor código livre de cada comprimento, em ordem)
        std::vector<Huffman::Code> codes;
        uint32_t marker[33] = {};
        int used = 0, lastUsed = -1;
        for (int i = 0; i < cb.entries; i++) if (len[i]) { used++; lastUsed = i; }
        if (used == 1) {
            codes.push_back({0, 1, lastUsed});
            codes.push_back({1, 1, lastUsed});
        } else {
            for (int i = 0; i < cb.entries; i++) {
                int l = len[i];
                if (!l) continue;
                uint32_t entry = marker[l];
                if (l < 32 && (entry >> l)) return fail("codebook superespecificado");
                codes.push_back({entry, l, i});
                for (int j = l; j > 0; j--) {
                    if (marker[j] & 1) {
                        if (j == 1) marker[1]++;
                        else marker[j] = marker[j - 1] << 1;
                        break;
                    }
                    marker[j]++;
                }
                for (int j = l + 1; j < 33; j++) {
                    if ((marker[j] >> 1) == entry) { entry = marker[j]; marker[j] = marker[j - 1] << 1; }
                    else break;
                }
            }
        }
        if (!codes.empty()) cb.huff.build(codes, 10, true);
        int lookup = (int)br.get(4);
        if (lookup == 1 || lookup == 2) {
            float minV = float32Unpack(br.get(32));
            float delta = float32Unpack(br.get(32));
            int bits = (int)br.get(4) + 1;
            bool seq = br.get1();
            int nvals = lookup == 1 ? lookup1Values(cb.entries, cb.dims) : cb.entries * cb.dims;
            std::vector<int> mult(nvals);
            for (auto& m : mult) m = (int)br.get(bits);
            if (br.overrun()) return fail("fim inesperado no lookup");
            cb.values.resize((size_t)cb.entries * cb.dims);
            for (int e = 0; e < cb.entries; e++) {
                float last = 0;
                int div = 1;
                for (int d = 0; d < cb.dims; d++) {
                    int mo = lookup == 1 ? (e / div) % nvals : e * cb.dims + d;
                    float v = mult[mo] * delta + minV + last;
                    cb.values[(size_t)e * cb.dims + d] = v;
                    if (seq) last = v;
                    if (lookup == 1) div *= nvals;
                }
            }
            cb.scalarOnly = false;
        } else if (lookup != 0) return fail("tipo de lookup");
    }

    // transformadas de tempo (reservado)
    int ntime = (int)br.get(6) + 1;
    for (int i = 0; i < ntime; i++) if (br.get(16) != 0) return fail("time domain");

    // floors
    int nfloors = (int)br.get(6) + 1;
    floors_.resize(nfloors);
    for (auto& f : floors_) {
        int type = (int)br.get(16);
        if (type == 0) return fail("floor tipo 0 (arquivos Vorbis muito antigos) não suportado");
        if (type != 1) return fail("tipo de floor");
        f.partitions = (int)br.get(5);
        f.partClass.resize(f.partitions);
        int maxClass = -1;
        for (auto& c : f.partClass) { c = (int)br.get(4); maxClass = std::max(maxClass, c); }
        for (int c = 0; c <= maxClass; c++) {
            f.classDims[c] = (int)br.get(3) + 1;
            f.classSub[c] = (int)br.get(2);
            f.classMaster[c] = f.classSub[c] ? (int)br.get(8) : -1;
            if (f.classMaster[c] >= nbooks) return fail("livro mestre");
            for (int k = 0; k < (1 << f.classSub[c]); k++) {
                f.subBooks[c][k] = (int)br.get(8) - 1;
                if (f.subBooks[c][k] >= nbooks) return fail("sub-livro");
            }
        }
        f.multiplier = (int)br.get(2) + 1;
        int rangeBits = (int)br.get(4);
        f.x = {0, 1 << rangeBits};
        for (int p = 0; p < f.partitions; p++)
            for (int d = 0; d < f.classDims[f.partClass[p]]; d++) f.x.push_back((int)br.get(rangeBits));
        f.values = (int)f.x.size();
        if (f.values > 65) return fail("floor com pontos demais");
        f.sortIdx.resize(f.values);
        for (int i = 0; i < f.values; i++) f.sortIdx[i] = i;
        std::stable_sort(f.sortIdx.begin(), f.sortIdx.end(), [&](int a, int b) { return f.x[a] < f.x[b]; });
        f.lowN.assign(f.values, 0); f.highN.assign(f.values, 1);
        for (int i = 2; i < f.values; i++) {
            int lo = -1, hi = -1;
            for (int j = 0; j < i; j++) {
                if (f.x[j] < f.x[i] && (lo < 0 || f.x[j] > f.x[lo])) lo = j;
                if (f.x[j] > f.x[i] && (hi < 0 || f.x[j] < f.x[hi])) hi = j;
            }
            f.lowN[i] = lo < 0 ? 0 : lo; f.highN[i] = hi < 0 ? 1 : hi;
        }
    }

    // resíduos
    int nres = (int)br.get(6) + 1;
    residues_.resize(nres);
    for (auto& r : residues_) {
        r.type = (int)br.get(16);
        if (r.type > 2) return fail("tipo de resíduo");
        r.begin = (int)br.get(24);
        r.end = (int)br.get(24);
        r.partSize = (int)br.get(24) + 1;
        r.classifications = (int)br.get(6) + 1;
        r.classbook = (int)br.get(8);
        if (r.classbook >= nbooks) return fail("classbook");
        std::vector<int> cascade(r.classifications);
        for (auto& c : cascade) {
            int lo = (int)br.get(3);
            int hi = br.get1() ? (int)br.get(5) : 0;
            c = hi * 8 + lo;
        }
        r.books.resize(r.classifications);
        for (int c = 0; c < r.classifications; c++)
            for (int k = 0; k < 8; k++) {
                r.books[c][k] = (cascade[c] & (1 << k)) ? (int)br.get(8) : -1;
                if (r.books[c][k] >= nbooks) return fail("livro de resíduo");
                if (r.books[c][k] >= 0 && books_[r.books[c][k]].values.empty()) return fail("livro de resíduo sem valores");
            }
    }

    // mapeamentos
    int nmaps = (int)br.get(6) + 1;
    maps_.resize(nmaps);
    for (auto& m : maps_) {
        if (br.get(16) != 0) return fail("tipo de mapeamento");
        m.submaps = br.get1() ? (int)br.get(4) + 1 : 1;
        if (br.get1()) {
            int steps = (int)br.get(8) + 1;
            int bits = ilog(channels - 1);
            for (int s = 0; s < steps; s++) {
                int a = (int)br.get(bits), b = (int)br.get(bits);
                if (a == b || a >= channels || b >= channels) return fail("acoplamento");
                m.mag.push_back(a); m.ang.push_back(b);
            }
        }
        if (br.get(2) != 0) return fail("mapeamento reservado");
        m.mux.assign(channels, 0);
        if (m.submaps > 1)
            for (auto& x : m.mux) { x = (int)br.get(4); if (x >= m.submaps) return fail("mux"); }
        for (int s = 0; s < m.submaps; s++) {
            br.get(8);
            m.floorOf[s] = (int)br.get(8);
            m.residueOf[s] = (int)br.get(8);
            if (m.floorOf[s] >= nfloors || m.residueOf[s] >= nres) return fail("submapa");
        }
    }

    // modos
    int nmodes = (int)br.get(6) + 1;
    modes_.resize(nmodes);
    for (auto& md : modes_) {
        md.blockflag = br.get1();
        if (br.get(16) != 0 || br.get(16) != 0) return fail("modo");
        md.mapping = (int)br.get(8);
        if (md.mapping >= nmaps) return fail("modo/mapeamento");
    }
    modeBits_ = ilog(nmodes - 1);
    if (!br.get1() || br.overrun()) return fail("framing do setup");
    return true;
}

bool VorbisDecoder::decodeFloor1(BitBufLE& br, const Floor1& f, int* y) const {
    if (!br.get1()) return false;
    static const int ranges[4] = {256, 128, 86, 64};
    const int range = ranges[f.multiplier - 1];
    const int rb = ilog(range - 1);
    y[0] = (int)br.get(rb);
    y[1] = (int)br.get(rb);
    int off = 2;
    for (int p = 0; p < f.partitions; p++) {
        int c = f.partClass[p];
        int cdim = f.classDims[c], cbits = f.classSub[c], csub = (1 << cbits) - 1;
        int cval = 0;
        if (cbits) cval = decodeScalar(br, books_[f.classMaster[c]]);
        for (int j = 0; j < cdim; j++) {
            int book = f.subBooks[c][cval & csub];
            cval >>= cbits;
            y[off++] = book >= 0 ? decodeScalar(br, books_[book]) : 0;
        }
    }
    return !br.overrun();
}

static void renderLine(int x0, int y0, int x1, int y1, int n, float* v) {
    int dy = y1 - y0, adx = x1 - x0, ady = std::abs(dy);
    int base = dy / adx;
    int sy = dy < 0 ? base - 1 : base + 1;
    int x = x0, y = y0, err = 0;
    ady -= std::abs(base) * adx;
    if (x < n) v[x] = kVorbisInverseDb[std::clamp(y, 0, 255)];
    for (x = x0 + 1; x < x1 && x < n; x++) {
        err += ady;
        if (err >= adx) { err -= adx; y += sy; } else y += base;
        v[x] = kVorbisInverseDb[std::clamp(y, 0, 255)];
    }
}

void VorbisDecoder::renderFloor1(const Floor1& f, int* y, int n2, float* out) const {
    static const int ranges[4] = {256, 128, 86, 64};
    const int range = ranges[f.multiplier - 1];
    int fy[65];
    bool step2[65];
    fy[0] = y[0]; fy[1] = y[1];
    step2[0] = step2[1] = true;
    for (int i = 2; i < f.values; i++) {
        int lo = f.lowN[i], hi = f.highN[i];
        int x0 = f.x[lo], y0 = fy[lo], x1 = f.x[hi], y1 = fy[hi];
        int dy = y1 - y0, adx = x1 - x0, ady = std::abs(dy);
        int err = ady * (f.x[i] - x0);
        int offv = adx ? err / adx : 0;
        int pred = dy < 0 ? y0 - offv : y0 + offv;
        int val = y[i];
        int highroom = range - pred, lowroom = pred;
        int room = (highroom < lowroom ? highroom : lowroom) * 2;
        if (val) {
            step2[lo] = step2[hi] = true;
            step2[i] = true;
            if (val >= room) fy[i] = highroom > lowroom ? val - lowroom + pred : pred - val + highroom - 1;
            else fy[i] = (val & 1) ? pred - (val + 1) / 2 : pred + val / 2;
        } else {
            step2[i] = false;
            fy[i] = pred;
        }
    }
    int hx = 0, hy = 0;
    int lx = 0, ly = fy[f.sortIdx[0]] * f.multiplier;
    for (int k = 1; k < f.values; k++) {
        int i = f.sortIdx[k];
        if (!step2[i]) continue;
        hy = fy[i] * f.multiplier;
        hx = f.x[i];
        if (hx > lx) renderLine(lx, ly, hx, hy, n2, out);
        lx = hx; ly = hy;
    }
    if (hx < n2) renderLine(hx, hy, n2, hy, n2, out);
}

void VorbisDecoder::decodeResidue(BitBufLE& br, const Residue& r, int n2, const std::vector<int>& chans, const bool* dnd) {
    const int nch = (int)chans.size();
    const Codebook& cbook = books_[r.classbook];
    const int cpc = cbook.dims;
    auto run = [&](int nvec, int size, float* const* vec, const bool* skip, int type) {
        int lb = std::min(r.begin, size), le = std::min(r.end, size);
        int toRead = le - lb;
        if (toRead <= 0) return;
        int parts = toRead / r.partSize;
        if (parts <= 0) return;
        if ((int)cls_.size() < nvec) cls_.resize(nvec);
        for (int j = 0; j < nvec; j++) cls_[j].assign(parts + cpc, 0);
        for (int pass = 0; pass < 8; pass++) {
            int pc = 0;
            while (pc < parts) {
                if (pass == 0) {
                    for (int j = 0; j < nvec; j++) {
                        if (skip[j]) continue;
                        int t = decodeScalar(br, cbook);
                        if (t < 0) return;
                        for (int i = cpc - 1; i >= 0; i--) {
                            if (pc + i < parts + cpc) cls_[j][pc + i] = t % r.classifications;
                            t /= r.classifications;
                        }
                    }
                }
                for (int i = 0; i < cpc && pc < parts; i++, pc++) {
                    for (int j = 0; j < nvec; j++) {
                        if (skip[j]) continue;
                        int book = r.books[cls_[j][pc]][pass];
                        if (book < 0) continue;
                        const Codebook& b = books_[book];
                        float* v = vec[j] + lb + pc * r.partSize;
                        const int dim = b.dims;
                        if (type == 0) {
                            int step = r.partSize / dim;
                            for (int s = 0; s < step; s++) {
                                int e = decodeScalar(br, b);
                                if (e < 0) return;
                                const float* val = &b.values[(size_t)e * dim];
                                for (int d = 0; d < dim; d++) v[s + d * step] += val[d];
                            }
                        } else {
                            for (int s = 0; s < r.partSize;) {
                                int e = decodeScalar(br, b);
                                if (e < 0) return;
                                const float* val = &b.values[(size_t)e * dim];
                                for (int d = 0; d < dim && s < r.partSize; d++) v[s++] += val[d];
                            }
                        }
                        if (br.overrun()) return;
                    }
                }
            }
        }
    };
    if (r.type == 2) {
        bool any = false;
        for (int j = 0; j < nch; j++) if (!dnd[j]) any = true;
        if (!any) return;
        resBig_.assign((size_t)n2 * nch, 0.f);
        float* big = resBig_.data();
        bool no = false;
        run(1, n2 * nch, &big, &no, 1);
        for (int j = 0; j < nch; j++) {
            float* d = spec_[chans[j]].data();
            for (int i = 0; i < n2; i++) d[i] = big[(size_t)i * nch + j];
        }
    } else {
        std::vector<float*> vec(nch);
        for (int j = 0; j < nch; j++) vec[j] = spec_[chans[j]].data();
        run(nch, n2, vec.data(), dnd, r.type);
    }
}

bool VorbisDecoder::decodePacket(const std::vector<uint8_t>& pkt) {
    BitBufLE br(pkt.data(), pkt.size());
    if (pkt.empty() || br.get1() != 0) return true;        // não é áudio: ignora
    int modeNum = (int)br.get(modeBits_);
    if (modeNum >= (int)modes_.size()) return false;
    const Mode& mode = modes_[modeNum];
    const int bf = mode.blockflag;
    const int n = bs_[bf], n2 = n / 2;
    int prevLong = 1, nextLong = 1;
    if (bf) { prevLong = br.get1(); nextLong = br.get1(); }
    const Mapping& map = maps_[mode.mapping];
    const int nch = info_.channels;

    bool noRes[256];
    int fy[256][65];
    for (int c = 0; c < nch; c++) {
        const Floor1& f = floors_[map.floorOf[map.mux[c]]];
        noRes[c] = !decodeFloor1(br, f, fy[c]);
        std::fill(spec_[c].begin(), spec_[c].begin() + n2, 0.f);
    }
    if (br.overrun()) {
        // pacote truncado: trata como silêncio
        for (int c = 0; c < nch; c++) noRes[c] = true;
    }
    bool floorUsed[256];
    for (int c = 0; c < nch; c++) floorUsed[c] = !noRes[c];
    for (size_t s = 0; s < map.mag.size(); s++)
        if (!noRes[map.mag[s]] || !noRes[map.ang[s]]) noRes[map.mag[s]] = noRes[map.ang[s]] = false;

    for (int sm = 0; sm < map.submaps; sm++) {
        std::vector<int> chans;
        bool dnd[256];
        for (int c = 0; c < nch; c++)
            if (map.mux[c] == sm) { dnd[chans.size()] = noRes[c]; chans.push_back(c); }
        if (!br.overrun()) decodeResidue(br, residues_[map.residueOf[sm]], n2, chans, dnd);
    }

    // desacoplamento (ordem inversa)
    for (int s = (int)map.mag.size() - 1; s >= 0; s--) {
        float* m = spec_[map.mag[s]].data();
        float* a = spec_[map.ang[s]].data();
        for (int i = 0; i < n2; i++) {
            float M = m[i], A = a[i], nm, na;
            if (M > 0) { if (A > 0) { nm = M; na = M - A; } else { na = M; nm = M + A; } }
            else { if (A > 0) { nm = M; na = M + A; } else { na = M; nm = M - A; } }
            m[i] = nm; a[i] = na;
        }
    }

    // floor × resíduo, IMDCT e janela
    for (int c = 0; c < nch; c++) {
        float* sp = spec_[c].data();
        if (!floorUsed[c]) { std::fill(sp, sp + n2, 0.f); }
        else {
            const Floor1& f = floors_[map.floorOf[map.mux[c]]];
            renderFloor1(f, fy[c], n2, floorBuf_.data());
            for (int i = 0; i < n2; i++) sp[i] *= floorBuf_[i];
        }
        float* o = pcm_[c].data();
        imdct_[bf].full(sp, o);
        // janela esquerda
        int lN = (bf && !prevLong) ? bs_[0] : n;          // tamanho do bloco que define a rampa
        int ls = lN / 2, lstart = n / 4 - ls / 2;
        const float* lsl = slope_[lN == bs_[0] ? 0 : 1].data();
        for (int i = 0; i < lstart; i++) o[i] = 0;
        for (int i = 0; i < ls; i++) o[lstart + i] *= lsl[i];
        int rN = (bf && !nextLong) ? bs_[0] : n;
        int rs = rN / 2, rstart = 3 * n / 4 - rs / 2;
        const float* rsl = slope_[rN == bs_[0] ? 0 : 1].data();
        for (int i = 0; i < rs; i++) o[rstart + i] *= rsl[rs - 1 - i];
        for (int i = rstart + rs; i < n; i++) o[i] = 0;
    }

    // sobreposição com o bloco anterior
    if (prevN_) {
        const int count = prevN_ / 4 + n / 4;
        const int cOff = n / 4 - prevN_ / 4;
        size_t base = pend_.size();
        pend_.resize(base + (size_t)count * nch);
        float* d = pend_.data() + base;
        for (int c = 0; c < nch; c++) {
            const int oc = nch <= 8 ? kVorbisToWav[nch][c] : c;
            const float* cur = pcm_[c].data();
            const float* pr = prevRight_[c].data();
            for (int i = 0; i < count; i++) {
                int ci = cOff + i;
                float v = (ci >= 0 && ci < n) ? cur[ci] : 0.f;
                if (i < prevN_ / 2) v += pr[i];
                d[(size_t)i * nch + oc] = v;
            }
        }
    }
    for (int c = 0; c < nch; c++) memcpy(prevRight_[c].data(), pcm_[c].data() + n2, sizeof(float) * n2);
    prevN_ = n;
    return true;
}

void VorbisDecoder::restart(bool fromStart, int64_t target) {
    prevN_ = 0;
    pend_.clear();
    pendPos_ = 0;
    anchored_ = false;
    eos_ = false;
    atStart_ = fromStart;
    discardUntil_ = target;
    if (fromStart) ogg_.seekRaw(dataStart_);
}

// Lê e decodifica o próximo pacote, cuidando da âncora de granule.
bool VorbisDecoder::pump() {
    if (eos_) return false;
    OggDemuxer::Packet p;
    if (!ogg_.next(p)) { eos_ = true; return false; }
    const int nch = info_.channels;
    size_t before = pend_.size() / nch;
    decodePacket(p.data);
    size_t after = pend_.size() / nch;
    if (p.granule >= 0) {
        if (!anchored_) {
            int64_t start = p.granule - (int64_t)(after - pendPos_);
            // pendPos_ é 0 antes de ancorar
            if (atStart_ && start < 0) {
                // corte no início (stream que começa "antes de zero")
                size_t drop = (size_t)std::min<int64_t>(-start, (int64_t)after);
                pend_.erase(pend_.begin(), pend_.begin() + drop * nch);
                after -= drop;
                start = p.granule - (int64_t)after;
            }
            pendStart_ = start;
            anchored_ = true;
        } else {
            int64_t end = pendStart_ + (int64_t)after;
            if (p.eos && p.granule < end) {
                // corte no fim
                int64_t keep = std::max<int64_t>((int64_t)before, (int64_t)after - (end - p.granule));
                (void)before;
                keep = std::max<int64_t>(keep, 0);
                pend_.resize((size_t)keep * nch);
            }
        }
    }
    if (p.eos) eos_ = true;
    return true;
}

int VorbisDecoder::read(float* out, int maxFrames) {
    const int nch = info_.channels;
    int done = 0;
    const int64_t endAbs = origin_ + total_;
    while (done < maxFrames) {
        size_t avail = pend_.size() / nch - pendPos_;
        if (anchored_ && avail > 0) {
            int64_t abs = pendStart_ + (int64_t)pendPos_;
            if (abs < discardUntil_) {
                size_t skip = (size_t)std::min<int64_t>((int64_t)avail, discardUntil_ - abs);
                pendPos_ += skip;
                continue;
            }
            if (total_ > 0 && abs >= endAbs) { pendPos_ = pend_.size() / nch; break; }
            size_t n = std::min<size_t>(avail, (size_t)(maxFrames - done));
            if (total_ > 0) n = (size_t)std::min<int64_t>((int64_t)n, endAbs - abs);
            memcpy(out + (size_t)done * nch, pend_.data() + pendPos_ * nch, sizeof(float) * n * nch);
            pendPos_ += n;
            done += (int)n;
            continue;
        }
        // compacta o que já foi entregue
        if (pendPos_ > 0) {
            pend_.erase(pend_.begin(), pend_.begin() + pendPos_ * nch);
            if (anchored_) pendStart_ += (int64_t)pendPos_;
            pendPos_ = 0;
        }
        if (!pump()) {
            // fim sem âncora final: entrega o que houver
            if (!anchored_ && !pend_.empty()) { anchored_ = true; pendStart_ = origin_; continue; }
            break;
        }
    }
    return done;
}

bool VorbisDecoder::seek(int64_t frame) {
    int64_t target = origin_ + std::max<int64_t>(0, frame);
    // perto do começo: decodifica do início
    if (frame < 2 * bs_[1]) {
        restart(true, target);
        return true;
    }
    restart(false, target);
    ogg_.seekGranule(target - 2 * bs_[1], dataStart_);
    atStart_ = false;
    return true;
}

} // namespace pm
