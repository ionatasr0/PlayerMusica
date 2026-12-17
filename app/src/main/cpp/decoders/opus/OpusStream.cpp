#include "OpusStream.h"
#include "celt_tables.inc"
#include <algorithm>
#include <cstring>
#include <vector>

namespace pm {

enum { BW_NB = 0, BW_MB, BW_WB, BW_SWB, BW_FB };

void OpusStream::init(int channels) {
    channels_ = channels;
    celt_.init(channels);
    reset();
}

void OpusStream::reset() {
    celt_.reset();
    silk_.reset();
    mode_ = prevMode_ = 0;
    prevRedundancy_ = false;
    bandwidth_ = 0;
    frameSize_ = 960;
    streamChannels_ = channels_;
    celtEnd_ = 21;
}

static int parseSize(const uint8_t* d, int len, int16_t* size) {
    if (len < 1) { *size = -1; return -1; }
    if (d[0] < 252) { *size = d[0]; return 1; }
    if (len < 2) { *size = -1; return -1; }
    *size = (int16_t)(4 * d[1] + d[0]);
    return 2;
}

int OpusStream::parse(const uint8_t* data0, int len, bool selfDelimited, int* frameOffs, int16_t* size, int* packetLen) {
    const uint8_t* data = data0;
    if (len <= 0) return -1;
    int framesize = samplesPerFrame(data[0]);
    int pad = 0, count = 0, cbr = 0;
    uint8_t toc = *data++;
    len--;
    int lastSize = len;
    switch (toc & 3) {
        case 0: count = 1; break;
        case 1:
            count = 2; cbr = 1;
            if (!selfDelimited) {
                if (len & 1) return -1;
                lastSize = len / 2;
                size[0] = (int16_t)lastSize;
            }
            break;
        case 2: {
            count = 2;
            int bytes = parseSize(data, len, size);
            len -= bytes;
            if (bytes < 0 || size[0] < 0 || size[0] > len) return -1;
            data += bytes;
            lastSize = len - size[0];
            break;
        }
        default: {
            if (len < 1) return -1;
            int ch = *data++;
            count = ch & 0x3F;
            if (count <= 0 || framesize * count > 5760) return -1;
            len--;
            if (ch & 0x40) {
                int p;
                do {
                    if (len <= 0) return -1;
                    p = *data++;
                    len--;
                    int t = p == 255 ? 254 : p;
                    len -= t;
                    pad += t;
                } while (p == 255);
            }
            if (len < 0) return -1;
            cbr = !(ch & 0x80);
            if (!cbr) {
                lastSize = len;
                for (int i = 0; i < count - 1; i++) {
                    int bytes = parseSize(data, len, size + i);
                    len -= bytes;
                    if (bytes < 0 || size[i] < 0 || size[i] > len) return -1;
                    data += bytes;
                    lastSize -= bytes + size[i];
                }
                if (lastSize < 0) return -1;
            } else if (!selfDelimited) {
                lastSize = len / count;
                if (lastSize * count != len) return -1;
                for (int i = 0; i < count - 1; i++) size[i] = (int16_t)lastSize;
            }
        }
    }
    if (selfDelimited) {
        int bytes = parseSize(data, len, size + count - 1);
        len -= bytes;
        if (bytes < 0 || size[count - 1] < 0 || size[count - 1] > len) return -1;
        data += bytes;
        if (cbr) {
            if (size[count - 1] * count > len) return -1;
            for (int i = 0; i < count - 1; i++) size[i] = size[count - 1];
        } else if (bytes + size[count - 1] > lastSize) return -1;
    } else {
        if (lastSize > 1275) return -1;
        size[count - 1] = (int16_t)lastSize;
    }
    for (int i = 0; i < count; i++) {
        frameOffs[i] = (int)(data - data0);
        data += size[i];
    }
    if (packetLen) *packetLen = pad + (int)(data - data0);
    return count;
}

void OpusStream::smoothFade(const float* in1, const float* in2, float* out, int overlap) {
    for (int c = 0; c < channels_; c++)
        for (int i = 0; i < overlap; i++) {
            float w = kWindow120[i] * kWindow120[i];
            out[i * channels_ + c] = w * in2[i * channels_ + c] + (1.f - w) * in1[i * channels_ + c];
        }
}

int OpusStream::decodeFrame(const uint8_t* data, int len, float* pcm, int frameSize) {
    const int F20 = 960, F10 = 480, F5 = 240, F2_5 = 120;
    const int CH = channels_;
    if (frameSize < F2_5) return -1;
    frameSize = std::min(frameSize, 2880);
    if (len <= 1) { data = nullptr; frameSize = std::min(frameSize, frameSize_); }
    int audiosize, mode, bandwidth;
    RangeDecoder dec;
    if (data) {
        audiosize = frameSize_;
        mode = mode_;
        bandwidth = bandwidth_;
        dec.init(data, (uint32_t)len);
    } else {
        audiosize = frameSize;
        mode = prevRedundancy_ ? MODE_CELT : prevMode_;
        bandwidth = -1;
        if (mode == 0) { std::fill(pcm, pcm + (size_t)audiosize * CH, 0.f); return audiosize; }
        if (audiosize > F20) {
            int done = 0;
            while (audiosize > 0) {
                int r = decodeFrame(nullptr, 0, pcm + (size_t)done * CH, std::min(audiosize, F20));
                if (r <= 0) break;
                done += r;
                audiosize -= r;
            }
            return frameSize;
        } else if (audiosize < F20) {
            if (audiosize > F10) audiosize = F10;
            else if (mode != MODE_SILK && audiosize > F5 && audiosize < F10) audiosize = F5;
        }
    }

    bool transition = false;
    if (data && prevMode_ > 0 &&
        ((mode == MODE_CELT && prevMode_ != MODE_CELT && !prevRedundancy_) || (mode != MODE_CELT && prevMode_ == MODE_CELT)))
        transition = true;
    std::vector<float> pcmTransition;
    if (transition && mode == MODE_CELT) {
        pcmTransition.assign((size_t)F5 * CH, 0.f);
        decodeFrame(nullptr, 0, pcmTransition.data(), std::min(F5, audiosize));
    }
    if (audiosize > frameSize) return -1;
    frameSize = audiosize;

    std::vector<int16_t> pcmSilk;
    if (mode != MODE_CELT) {
        pcmSilk.assign((size_t)std::max(frameSize, F10) * CH, 0);
        if (prevMode_ == MODE_CELT) silk_.reset();
        int payloadMs = std::max(10, 1000 * audiosize / 48000);
        int internalRate = 16000;
        if (data && mode == MODE_SILK) internalRate = bandwidth == BW_NB ? 8000 : bandwidth == BW_MB ? 12000 : 16000;
        int lost = data == nullptr ? 1 : 0;
        int decoded = 0;
        do {
            int n = 0;
            int r = silk_.decode(dec, lost, decoded == 0, streamChannels_, internalRate, payloadMs, CH,
                                 pcmSilk.data() + (size_t)decoded * CH, &n);
            if (r || n <= 0) {
                if (lost) { n = frameSize - decoded; std::fill(pcmSilk.begin() + (size_t)decoded * CH, pcmSilk.end(), 0); }
                else return -1;
            }
            decoded += n;
        } while (decoded < frameSize);
    }

    int startBand = 0, redundancy = 0, celtToSilk = 0, redundancyBytes = 0;
    if (mode != MODE_CELT && data && dec.tell() + 17 + 20 * (mode_ == MODE_HYBRID) <= 8 * len) {
        redundancy = mode == MODE_HYBRID ? dec.bitLogp(12) : 1;
        if (redundancy) {
            celtToSilk = dec.bitLogp(1);
            redundancyBytes = mode == MODE_HYBRID ? (int)dec.decodeUint(256) + 2 : len - ((dec.tell() + 7) >> 3);
            len -= redundancyBytes;
            if (len * 8 < dec.tell()) { len = 0; redundancyBytes = 0; redundancy = 0; }
            dec.storage -= redundancyBytes;
        }
    }
    if (mode != MODE_CELT) startBand = 17;
    if (redundancy) transition = false;
    if (transition && mode != MODE_CELT) {
        pcmTransition.assign((size_t)F5 * CH, 0.f);
        decodeFrame(nullptr, 0, pcmTransition.data(), std::min(F5, audiosize));
    }
    if (bandwidth >= 0) {
        switch (bandwidth) {
            case BW_NB: celtEnd_ = 13; break;
            case BW_MB: case BW_WB: celtEnd_ = 17; break;
            case BW_SWB: celtEnd_ = 19; break;
            default: celtEnd_ = 21; break;
        }
    }
    const int C = streamChannels_;

    std::vector<float> redundantAudio;
    if (redundancy) redundantAudio.assign((size_t)F5 * CH, 0.f);
    if (redundancy && celtToSilk) {
        RangeDecoder rd;
        rd.init(data + len, (uint32_t)redundancyBytes);
        celt_.decode(rd, redundancyBytes, redundantAudio.data(), F5, C, 0, celtEnd_);
    }

    if (mode != MODE_SILK) {
        int celtFrame = std::min(F20, frameSize);
        if (mode != prevMode_ && prevMode_ > 0 && !prevRedundancy_) celt_.reset();
        if (data) celt_.decode(dec, len, pcm, celtFrame, C, startBand, celtEnd_);
        else { RangeDecoder dummy; celt_.decode(dummy, 0, pcm, celtFrame, C, startBand, celtEnd_); }
    } else {
        std::fill(pcm, pcm + (size_t)frameSize * CH, 0.f);
        if (prevMode_ == MODE_HYBRID && !(redundancy && celtToSilk && prevRedundancy_)) {
            static const uint8_t silence[2] = {0xFF, 0xFF};
            RangeDecoder sd;
            sd.init(silence, 2);
            celt_.decode(sd, 2, pcm, F2_5, C, 0, celtEnd_);
        }
    }
    if (mode != MODE_CELT)
        for (int i = 0; i < frameSize * CH; i++) pcm[i] += pcmSilk[i] * (1.f / 32768);

    if (redundancy && !celtToSilk) {
        celt_.reset();
        RangeDecoder rd;
        rd.init(data + len, (uint32_t)redundancyBytes);
        celt_.decode(rd, redundancyBytes, redundantAudio.data(), F5, C, 0, celtEnd_);
        smoothFade(pcm + CH * (frameSize - F2_5), redundantAudio.data() + CH * F2_5, pcm + CH * (frameSize - F2_5), F2_5);
    }
    if (redundancy && celtToSilk && (prevMode_ != MODE_SILK || prevRedundancy_)) {
        for (int i = 0; i < F2_5 * CH; i++) pcm[i] = redundantAudio[i];
        smoothFade(redundantAudio.data() + CH * F2_5, pcm + CH * F2_5, pcm + CH * F2_5, F2_5);
    }
    if (transition) {
        if (audiosize >= F5) {
            for (int i = 0; i < CH * F2_5; i++) pcm[i] = pcmTransition[i];
            smoothFade(pcmTransition.data() + CH * F2_5, pcm + CH * F2_5, pcm + CH * F2_5, F2_5);
        } else {
            smoothFade(pcmTransition.data(), pcm, pcm, F2_5);
        }
    }
    prevMode_ = mode;
    prevRedundancy_ = redundancy && !celtToSilk;
    return audiosize;
}

int OpusStream::decode(const uint8_t* data, int len, bool selfDelimited, float* pcm, int maxFrames, int* consumed) {
    int offs[48];
    int16_t sizes[48];
    int plen = 0;
    int count = parse(data, len, selfDelimited, offs, sizes, &plen);
    if (consumed) *consumed = plen;
    if (count < 0) return -1;
    uint8_t toc = data[0];
    int fs = samplesPerFrame(toc);
    if (fs * count > maxFrames) return -1;
    if (toc & 0x80) {
        mode_ = MODE_CELT;
        int bw = BW_MB + ((toc >> 5) & 3);
        bandwidth_ = bw == BW_MB ? BW_NB : bw;
    } else if ((toc & 0x60) == 0x60) {
        mode_ = MODE_HYBRID;
        bandwidth_ = (toc & 0x10) ? BW_FB : BW_SWB;
    } else {
        mode_ = MODE_SILK;
        bandwidth_ = BW_NB + ((toc >> 5) & 3);
    }
    frameSize_ = fs;
    streamChannels_ = (toc & 4) ? 2 : 1;
    int n = 0;
    for (int i = 0; i < count; i++) {
        int r = decodeFrame(data + offs[i], sizes[i], pcm + (size_t)n * channels_, maxFrames - n);
        if (r < 0) return r;
        n += r;
    }
    return n;
}

int OpusStream::conceal(float* pcm, int frames) {
    int n = 0;
    while (n < frames) {
        int r = decodeFrame(nullptr, 0, pcm + (size_t)n * channels_, std::min(frames - n, 960));
        if (r <= 0) break;
        n += r;
    }
    return n;
}

} // namespace pm
