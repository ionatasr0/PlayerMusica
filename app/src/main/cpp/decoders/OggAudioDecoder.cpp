#include "OggAudioDecoder.h"
#include <algorithm>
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
    if (fromStart) ogg_.seekRaw(dataStart_);
}

bool OggAudioDecoder::pump() {
    if (eos_) return false;
    OggDemuxer::Packet p;
    if (!ogg_.next(p)) { eos_ = true; return false; }
    const int nch = info_.channels;
    size_t before = pend_.size() / nch;
    decodeAudioPacket(p.data);
    size_t after = pend_.size() / nch;
    if (p.granule >= 0) {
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
    (void)before;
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
    ogg_.seekGranule(target - preroll_, dataStart_);
    return true;
}

} // namespace pm
