#include "OggAudioDecoder.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace pm {

void OggAudioDecoder::finishOpen(int64_t lastGranule) {
    restart(true, origin_);
    total_ = lastGranule > origin_ ? lastGranule - origin_ : 0;
    info_.totalFrames = total_;
}

void OggAudioDecoder::restart(bool fromStart, int64_t target) {
    resetCodec();
    pend_.clear();
    pendPos_ = 0;
    anchored_ = false;
    eos_ = false;
    atStart_ = fromStart;
    discardUntil_ = target;
    mkvAnchor_ = -1;
    if (fromStart) {
        if (useMkv_) mkv_.rewind();
        else ogg_.seekRaw(dataStart_);
    }
}

int64_t OggAudioDecoder::clusterAnchor(size_t idx) {
    if (idx < clusterEnd0_.size()) return clusterEnd0_[idx];
    if (clusterEnd0_.empty()) { scanReset(); scanPos_ = 0; }
    std::vector<std::vector<uint8_t>> heads;
    while (clusterEnd0_.size() <= idx && clusterEnd0_.size() < mkv_.clusterCount()) {
        mkv_.frameHeads(clusterEnd0_.size(), 4, heads);
        int64_t first = -1;
        for (size_t i = 0; i < heads.size(); i++) {
            scanPos_ += scanFrame(heads[i]);
            if (i == 0) first = scanPos_;
        }
        clusterEnd0_.push_back(first);
    }
    return idx < clusterEnd0_.size() ? clusterEnd0_[idx] : -1;
}

int64_t OggAudioDecoder::nsToSamples(int64_t ns) const {
    return (int64_t)std::llround((double)ns * info_.sampleRate / 1e9);
}

bool OggAudioDecoder::openMatroska(Source* src, MatroskaDemuxer::Codec want, std::string* error, bool* isMkv) {
    uint8_t b[4] = {};
    src->seek(0);
    *isMkv = src->read(b, 4) == 4 && MatroskaDemuxer::isMatroska(b);
    if (!*isMkv) { src->seek(0); return false; }
    if (!mkv_.open(src, error)) return false;
    if (mkv_.codec != want) { *error = "Matroska: codec " + mkv_.codecId + " inesperado"; return false; }
    useMkv_ = true;
    return true;
}

bool OggAudioDecoder::pump() {
    if (eos_) return false;
    OggDemuxer::Packet p;
    int64_t pts = -1, discard = 0;
    if (useMkv_) {
        MatroskaDemuxer::Packet mp;
        if (!mkv_.next(mp)) { eos_ = true; return false; }
        p.data = std::move(mp.data);
        p.eos = mp.eos;
        if (mp.ptsNs != MatroskaDemuxer::kNoPts) pts = nsToSamples(mp.ptsNs);
        discard = nsToSamples(mp.discardNs);
    } else if (!ogg_.next(p)) { eos_ = true; return false; }
    const int nch = info_.channels;
    size_t before = pend_.size() / nch;
    decodeAudioPacket(p.data);
    size_t after = pend_.size() / nch;
    if (useMkv_) {
        if (!anchored_ && mkvAnchor_ >= 0) {
            // depois de uma busca: posição exata do fim deste pacote, como no Ogg
            pendStart_ = mkvAnchor_ - (int64_t)after;
            anchored_ = true;
        }
        // do início: o tempo do bloco é o início das amostras deste pacote
        if (!anchored_ && pts != -1) {
            int64_t start = pts - (int64_t)before;
            if (atStart_ && start < 0) {
                size_t drop = (size_t)std::min<int64_t>(-start, (int64_t)after);
                pend_.erase(pend_.begin(), pend_.begin() + drop * nch);
                after -= drop;
                start = pts - (int64_t)before + (int64_t)drop;
            }
            pendStart_ = start;
            anchored_ = true;
        }
        // DiscardPadding: corta o fim sobre as amostras realmente decodificadas
        // (os tempos do Matroska são arredondados e não servem para isso)
        if (p.eos && discard > 0) {
            int64_t keep = std::max<int64_t>((int64_t)after - discard, (int64_t)pendPos_);
            pend_.resize((size_t)keep * nch);
        }
    } else if (p.granule >= 0) {
        if (!anchored_) {
            int64_t start = p.granule - (int64_t)after;
            if (atStart_ && start < 0) {
                // fluxo que começa "antes de zero": corta o excesso do início
                size_t drop = (size_t)std::min<int64_t>(-start, (int64_t)after);
                pend_.erase(pend_.begin(), pend_.begin() + drop * nch);
                after -= drop;
                start = p.granule - (int64_t)after;
            }
            pendStart_ = start;
            anchored_ = true;
        } else if (p.eos) {
            int64_t end = pendStart_ + (int64_t)after;
            if (p.granule < end) {
                int64_t keep = std::max<int64_t>((int64_t)after - (end - p.granule), (int64_t)pendPos_);
                pend_.resize((size_t)keep * nch);
            }
        }
    }
    if (p.eos) eos_ = true;
    return true;
}

int OggAudioDecoder::read(float* out, int maxFrames) {
    const int nch = info_.channels;
    int done = 0;
    const int64_t endAbs = origin_ + total_;
    while (done < maxFrames) {
        size_t avail = pend_.size() / nch - pendPos_;
        if (anchored_ && avail > 0) {
            int64_t abs = pendStart_ + (int64_t)pendPos_;
            if (abs < discardUntil_) {
                pendPos_ += (size_t)std::min<int64_t>((int64_t)avail, discardUntil_ - abs);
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
        if (pendPos_ > 0) {
            pend_.erase(pend_.begin(), pend_.begin() + pendPos_ * nch);
            if (anchored_) pendStart_ += (int64_t)pendPos_;
            pendPos_ = 0;
        }
        if (!pump()) {
            if (!anchored_ && !pend_.empty()) { anchored_ = true; pendStart_ = origin_; continue; }
            break;
        }
    }
    return done;
}

bool OggAudioDecoder::seek(int64_t frame) {
    int64_t target = origin_ + std::max<int64_t>(0, frame);
    if (target - origin_ < 2 * preroll_) { restart(true, target); return true; }
    restart(false, target);
    if (useMkv_) {
        size_t idx = mkv_.seekNs((int64_t)((double)(target - preroll_) * 1e9 / info_.sampleRate));
        // tempos arredondados podem pôr o cluster depois do ponto de pré-rolagem: recua
        while (idx > 0 && clusterAnchor(idx) > target - preroll_) idx--;
        size_t j = idx;
        while (j < mkv_.clusterCount() && clusterAnchor(j) < 0) j++;
        mkvAnchor_ = j < mkv_.clusterCount() ? clusterAnchor(j) : -1;
        mkv_.seekCluster(idx);
        if (mkvAnchor_ < 0) restart(true, target);
    } else {
        ogg_.seekGranule(target - preroll_, dataStart_);
    }
    return true;
}

} // namespace pm
