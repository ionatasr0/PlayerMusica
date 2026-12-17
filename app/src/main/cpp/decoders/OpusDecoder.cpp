#include "OpusDecoder.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace pm {

// ordem de canais Vorbis (família 1) → posição WAV
static const int8_t kVorbisToWavOpus[9][8] = {
    {}, {0}, {0, 1}, {0, 2, 1}, {0, 1, 2, 3}, {0, 2, 1, 3, 4},
    {0, 2, 1, 4, 5, 3}, {0, 2, 1, 5, 6, 4, 3}, {0, 2, 1, 6, 7, 4, 5, 3}};

// Amostras (a 48 kHz) de um pacote Opus, pelo TOC (RFC 6716, 3.1). 0 se inválido.
int OpusDecoder::packetSamples(const uint8_t* d, size_t len) {
    if (len < 1) return 0;
    int cfg = d[0] >> 3;
    static const int kSilk[4] = {480, 960, 1920, 2880};
    int spf = cfg < 12 ? kSilk[cfg & 3] : cfg < 16 ? ((cfg & 1) ? 960 : 480) : (120 << (cfg & 3));
    int count;
    switch (d[0] & 3) {
        case 0: count = 1; break;
        case 3: count = len >= 2 ? (d[1] & 0x3F) : 0; break;
        default: count = 2; break;
    }
    return spf * count;
}

bool OpusDecoder::open(Source* src, std::string* error) {
    bool mkv = false;
    if (openMatroska(src, MatroskaDemuxer::Codec::Opus, error, &mkv)) {
        if (!parseHead(mkv_.codecPrivate, error)) return false;
        // fim exato: tempo do último pacote + duração pelo TOC − DiscardPadding
        int64_t end = 0;
        auto last = mkv_.tail(1);
        if (!last.empty() && last[0].ptsNs != MatroskaDemuxer::kNoPts) {
            int64_t e = nsToSamples(last[0].ptsNs) + packetSamples(last[0].data.data(), last[0].data.size()) -
                        nsToSamples(last[0].discardNs);
            end = std::max<int64_t>(e, 0);
        } else if (mkv_.durationNs > 0) {
            end = origin_ + nsToSamples((int64_t)mkv_.durationNs);
        }
        finishOpen(end);
        // A duração pelo tempo do bloco pode errar até 1 ms para cada lado; o corte
        // exato do fim vem do DiscardPadding, então o limite fica com folga.
        if (total_ > 0) total_ += 48;
        if (total_ > 0) info_.bitrateKbps = (int)(src->size() * 8 * 48000 / total_ / 1000);
        return true;
    }
    if (mkv) return false;
    if (!ogg_.open(src, error)) return false;
    OggDemuxer::Packet head, tags;
    if (!ogg_.next(head)) { *error = "Opus: cabeçalho OpusHead ausente"; return false; }
    if (!parseHead(head.data, error)) return false;
    if (!ogg_.next(tags)) { *error = "Opus: cabeçalho de comentários ausente"; return false; }
    dataStart_ = ogg_.pageOffset();
    finishOpen(ogg_.lastGranule());
    if (total_ > 0) info_.bitrateKbps = (int)(src->size() * 8 * 48000 / total_ / 1000);
    return true;
}

bool OpusDecoder::parseHead(const std::vector<uint8_t>& headData, std::string* error) {
    if (!isOpusHeader(headData)) { *error = "Opus: cabeçalho OpusHead ausente"; return false; }
    const auto& head = headData;
    const uint8_t* h = head.data();
    if ((h[8] & 0xF0) != 0) { *error = "Opus: versão de cabeçalho não suportada"; return false; }
    int channels = h[9];
    int preSkip = h[10] | h[11] << 8;
    int16_t gainQ8 = (int16_t)(h[16] | h[17] << 8);
    int family = h[18];
    if (channels < 1 || channels > 8) { *error = "Opus: número de canais não suportado"; return false; }
    int nStreams = 1;
    std::vector<int> map(channels);
    if (family == 0) {
        if (channels > 2) { *error = "Opus: cabeçalho inválido"; return false; }
        coupled_ = channels == 2;
        for (int c = 0; c < channels; c++) map[c] = c;
    } else {
        if (head.size() < 21u + channels) { *error = "Opus: cabeçalho inválido"; return false; }
        nStreams = h[19];
        coupled_ = h[20];
        if (nStreams < 1 || coupled_ > nStreams) { *error = "Opus: cabeçalho inválido"; return false; }
        for (int c = 0; c < channels; c++) {
            map[c] = h[21 + c];
            if (map[c] != 255 && map[c] >= nStreams + coupled_) { *error = "Opus: mapa de canais inválido"; return false; }
        }
    }
    // reordena para WAV quando a família segue a ordem Vorbis
    mapping_.assign(channels, 255);
    for (int c = 0; c < channels; c++) {
        int oc = (family == 1) ? kVorbisToWavOpus[channels][c] : c;
        mapping_[oc] = map[c];
    }
    streams_.clear();
    for (int s = 0; s < nStreams; s++) {
        streams_.push_back(std::make_unique<OpusStream>());
        streams_.back()->init(s < coupled_ ? 2 : 1);
    }
    gain_ = (float)std::pow(10.0, gainQ8 / (20.0 * 256.0));
    info_.sampleRate = 48000;
    info_.channels = channels;
    info_.bitsPerSample = 0;
    info_.codec = useMkv_ ? std::string("Opus (") + mkv_.containerName() + ")" : "Opus";
    origin_ = preSkip;
    preroll_ = 3840;
    return true;
}

void OpusDecoder::resetCodec() {
    for (auto& s : streams_) s->reset();
}

void OpusDecoder::decodeAudioPacket(const std::vector<uint8_t>& pkt) {
    const int nch = info_.channels;
    const int ns = (int)streams_.size();
    const int maxF = 5760;
    int decCh = ns + coupled_;
    tmp_.assign((size_t)maxF * 2 * ns, 0.f);
    const uint8_t* d = pkt.data();
    int left = (int)pkt.size();
    int frames = -1;
    bool bad = pkt.empty();
    for (int s = 0; s < ns && !bad; s++) {
        int cc = s < coupled_ ? 2 : 1;
        float* o = tmp_.data() + (size_t)s * maxF * 2;
        int used = 0;
        int r = streams_[s]->decode(d, left, s != ns - 1, o, maxF, &used);
        if (r < 0 || (frames >= 0 && r != frames)) { bad = true; break; }
        frames = r;
        d += used;
        left -= used;
        (void)cc;
    }
    if (bad) {
        // pacote corrompido: oculta a perda com a duração do último pacote bom
        frames = lastDuration_;
        for (int s = 0; s < ns; s++) streams_[s]->conceal(tmp_.data() + (size_t)s * maxF * 2, frames);
    }
    lastDuration_ = frames;
    size_t base = pend_.size();
    pend_.resize(base + (size_t)frames * nch);
    float* out = pend_.data() + base;
    for (int oc = 0; oc < nch; oc++) {
        int m = mapping_[oc];
        if (m == 255) { for (int i = 0; i < frames; i++) out[(size_t)i * nch + oc] = 0; continue; }
        int s, c, cc;
        if (m < 2 * coupled_) { s = m / 2; c = m & 1; cc = 2; }
        else { s = m - coupled_; c = 0; cc = 1; }
        const float* in = tmp_.data() + (size_t)s * maxF * 2;
        for (int i = 0; i < frames; i++) out[(size_t)i * nch + oc] = in[(size_t)i * cc + c] * gain_;
    }
    (void)decCh;
}

} // namespace pm
