#include "AacDecoder.h"
#include <algorithm>
#include <cstring>

namespace pm {

bool AacDecoder::open(Source* src, std::string* error) {
    src_ = src;
    if (adts_) {
        if (!openAdts(error)) return false;
    } else {
        if (!mp4_.open(src, error)) return false;
        if (mp4_.codec != 0x6d703461 /* mp4a */ || (mp4_.objectType && mp4_.objectType != 0x40 &&
            mp4_.objectType != 0x66 && mp4_.objectType != 0x67 && mp4_.objectType != 0x68)) {
            *error = "M4A com codec não suportado";
            return false;
        }
        if (!core_.configure(mp4_.config.data(), mp4_.config.size(), error)) return false;
        info_.bitrateKbps = (int)(mp4_.bitrate() / 1000);
        packets_ = std::move(mp4_.samples);
        setupSbr();
        timeScale_ = mp4_.timescale ? (double)core_.sampleRate() / mp4_.timescale : 1.0;
        skip_ = (int64_t)(mp4_.editSkip * timeScale_ + 0.5);
        int64_t total = mp4_.editLength >= 0 ? (int64_t)(mp4_.editLength * timeScale_ + 0.5)
                                             : (int64_t)(mp4_.mediaDuration * timeScale_ + 0.5) - skip_;
        end_ = skip_ + std::max<int64_t>(0, total);
    }
    info_.sampleRate = core_.sampleRate();
    info_.channels = core_.channels();
    info_.bitsPerSample = 0;
    info_.totalFrames = end_ - skip_;
    info_.codec = !core_.sbrEnabled() ? "AAC" : core_.channels() > (int)core_.coreChannels() ? "HE-AAC v2" : "HE-AAC";
    pcm_.resize((size_t)core_.frameLength() * info_.channels);
    pos_ = skip_;
    next_ = 0;
    noiseIndex_.assign(1, core_.noiseState());
    return true;
}

bool AacDecoder::openAdts(std::string* error) {
    int64_t size = src_->size();
    int64_t pos = 0;
    // pula ID3v2
    uint8_t h[10];
    src_->seek(0);
    if (src_->readFully(h, 10) && memcmp(h, "ID3", 3) == 0)
        pos = 10 + ((h[6] & 0x7f) << 21 | (h[7] & 0x7f) << 14 | (h[8] & 0x7f) << 7 | (h[9] & 0x7f));
    int profile = -1, rateIdx = 0, chcfg = 0;
    int64_t bytes = 0;
    while (pos + 7 <= size) {
        uint8_t a[9];
        src_->seek(pos);
        if (!src_->readFully(a, 7)) break;
        if (a[0] != 0xFF || (a[1] & 0xF6) != 0xF0) {
            if (packets_.empty()) { pos++; continue; }   // procura o primeiro sync
            break;
        }
        int prot = !(a[1] & 1);
        int len = (a[3] & 3) << 11 | a[4] << 3 | a[5] >> 5;
        int blocks = (a[6] & 3) + 1;
        int hdr = 7 + (prot ? 2 : 0);
        if (len < hdr || pos + len > size) break;
        if (profile < 0) {
            profile = (a[2] >> 6) + 1;
            rateIdx = (a[2] >> 2) & 15;
            chcfg = (a[2] & 1) << 2 | a[3] >> 6;
        }
        if (blocks == 1) packets_.push_back({pos + hdr, (uint32_t)(len - hdr)});
        bytes += len;
        pos += len;
    }
    if (packets_.empty() || profile < 0) { *error = "AAC (ADTS) sem quadros válidos"; return false; }
    if (!core_.configure(profile, rateIdx, chcfg, error)) return false;
    setupSbr();
    skip_ = 0;
    end_ = (int64_t)packets_.size() * core_.frameLength();
    info_.bitrateKbps = (int)(bytes * 8 * core_.sampleRate() / std::max<int64_t>(1, end_) / 1000);
    return true;
}

// HE-AAC: o SBR pode vir declarado no AudioSpecificConfig ou só aparecer nos elementos
// FIL (sinalização implícita, comum em ADTS). Decodifica os primeiros pacotes para ver.
void AacDecoder::setupSbr() {
    const bool mono = core_.coreChannels() == 1;
    if (2 * core_.coreRate() > 96000) return;
    core_.enableSbr(true, mono);
    std::vector<float> tmp((size_t)2048 * core_.channels());
    const uint32_t noise = core_.noiseState();
    for (size_t i = 0; i < packets_.size() && i < 8; i++) {
        const auto& p = packets_[i];
        pkt_.resize(p.size + 8);
        src_->seek(p.offset);
        if (!src_->readFully(pkt_.data(), p.size)) break;
        memset(pkt_.data() + p.size, 0, 8);
        core_.decode(pkt_.data(), p.size, tmp.data());
    }
    const bool on = core_.sbrSignaled() || core_.sbrSeen();
    // Mono com SBR implícito: o PS pode surgir a qualquer momento (sem ele, R = L),
    // então a saída já é estéreo, como no ffmpeg. Só o SBR explícito sem PS fica mono.
    const bool ps = mono && on && (core_.psSignaled() || core_.psSeen() || !core_.sbrSignaled());
    core_.enableSbr(on, ps);
    core_.reset();
    core_.restoreNoise(noise);
}

int64_t AacDecoder::packetTime(size_t i) const {
    if (adts_) return (int64_t)i * core_.frameLength();
    return (int64_t)(mp4_.sampleTime(i) * timeScale_ + 0.5);
}

size_t AacDecoder::packetAt(int64_t t) const {
    if (adts_) return (size_t)(t / core_.frameLength());
    return mp4_.sampleAt((int64_t)(t / timeScale_));
}

bool AacDecoder::decodePacket(size_t i, bool indexOnly) {
    const auto& p = packets_[i];
    pkt_.resize(p.size + 8);
    src_->seek(p.offset);
    if (!src_->readFully(pkt_.data(), p.size)) return false;
    memset(pkt_.data() + p.size, 0, 8);
    if (i % 32 == 0 && i / 32 == noiseIndex_.size())
        noiseIndex_.push_back(core_.noiseState());
    core_.decode(pkt_.data(), p.size, indexOnly ? nullptr : pcm_.data());   // bloco ruim vira silêncio, não erro
    if (indexOnly) return true;
    pcmStart_ = packetTime(i);
    pcmLen_ = core_.frameLength();
    return true;
}

int AacDecoder::read(float* out, int maxFrames) {
    const int ch = info_.channels;
    int done = 0;
    while (done < maxFrames && pos_ < end_) {
        int64_t off = pos_ - pcmStart_;
        if (pcmLen_ > 0 && off >= 0 && off < pcmLen_) {
            int n = (int)std::min<int64_t>({(int64_t)pcmLen_ - off, (int64_t)(maxFrames - done), end_ - pos_});
            memcpy(out + (size_t)done * ch, pcm_.data() + off * ch, sizeof(float) * n * ch);
            done += n;
            pos_ += n;
            continue;
        }
        if (next_ >= packets_.size()) break;
        if (!decodePacket(next_++)) return done > 0 ? done : -1;
        // pacote inteiro antes da posição: só serviu de pré-rolagem
    }
    return done;
}

bool AacDecoder::seek(int64_t frame) {
    int64_t target = skip_ + std::max<int64_t>(0, frame);
    if (target > end_) target = end_;
    size_t p = packetAt(target);
    if (p >= packets_.size()) p = packets_.empty() ? 0 : packets_.size() - 1;
    // pré-rolagem: um pacote para a sobreposição do MDCT; com SBR, mais alguns para os
    // bancos QMF e os envelopes codificados em delta no tempo
    const size_t pre = core_.sbrEnabled() ? 3 : 1;
    next_ = p > pre ? p - pre : 0;
    core_.reset();
    // Reconstitui a sequência PNS desde o último ponto conhecido.
    // Apenas o pacote anterior ao alvo precisa passar pelo banco de filtros.
    const size_t slot = std::min(next_ / 32, noiseIndex_.size() - 1);

    core_.restoreNoise(noiseIndex_[slot]);
    for (size_t i = slot * 32; i < next_; ++i) {
        if (!decodePacket(i, true)) return false;
    }
    pcmLen_ = 0;
    pos_ = target;
    return true;
}

} // namespace pm
