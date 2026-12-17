// PlayerMusica — identificação de formato e criação de decoders.
#include "Decoder.h"
#include "../decoders/WavDecoder.h"
#include "../decoders/FlacDecoder.h"
#include "../decoders/Mp3Decoder.h"
#include "../decoders/AacDecoder.h"
#include "../decoders/VorbisDecoder.h"
#include "../decoders/OpusDecoder.h"
#include "../decoders/WmaDecoder.h"
#include "../decoders/ApeDecoder.h"
#include "../decoders/AlacDecoder.h"
#include "../decoders/Mp4Demuxer.h"
#include "../decoders/MatroskaDemuxer.h"

namespace pm {
std::unique_ptr<Decoder> makeWmaLossless();

Format sniffFormat(Source* src) {
    uint8_t b[16] = {};
    src->seek(0);
    if (src->read(b, 16) < 4) return Format::Unknown;
    int64_t skip = 0;
    if (memcmp(b, "ID3", 3) == 0) {
        skip = 10 + ((b[6] & 0x7f) << 21 | (b[7] & 0x7f) << 14 | (b[8] & 0x7f) << 7 | (b[9] & 0x7f)) + ((b[5] & 0x10) ? 10 : 0);
        src->seek(skip);
        memset(b, 0, sizeof(b));
        src->read(b, 16);
        if (memcmp(b, "fLaC", 4) == 0) return Format::Flac;
        if (memcmp(b, "MAC ", 4) == 0) return Format::Ape;
        if (b[0] == 0xFF && (b[1] & 0xF6) == 0xF0) return Format::Aac;
        return Format::Mp3;   // ID3v2 sem outra assinatura → quase sempre MP3
    }
    if ((memcmp(b, "RIFF", 4) == 0 || memcmp(b, "RF64", 4) == 0) && memcmp(b + 8, "WAVE", 4) == 0) return Format::Wav;
    if (memcmp(b, "fLaC", 4) == 0) return Format::Flac;
    if (memcmp(b, "OggS", 4) == 0) return Format::Ogg;
    if (MatroskaDemuxer::isMatroska(b)) return Format::Matroska;
    if (memcmp(b + 4, "ftyp", 4) == 0) return Format::Mp4;
    if (memcmp(b, "MAC ", 4) == 0) return Format::Ape;
    static const uint8_t asf[8] = {0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11};
    if (memcmp(b, asf, 8) == 0) return Format::Wma;
    if (b[0] == 0xFF && (b[1] & 0xF6) == 0xF0) return Format::Aac;   // ADTS (layer = 00)
    if (b[0] == 0xFF && (b[1] & 0xE0) == 0xE0) return Format::Mp3;
    return Format::Unknown;
}

const char* formatName(Format f) {
    switch (f) {
        case Format::Wav: return "WAV";
        case Format::Flac: return "FLAC";
        case Format::Mp3: return "MP3";
        case Format::Ogg: return "OGG/Opus";
        case Format::Mp4: return "M4A";
        case Format::Aac: return "AAC";
        case Format::Wma: return "WMA";
        case Format::Ape: return "APE";
        case Format::Matroska: return "WebM/Matroska";
        default: return "desconhecido";
    }
}

std::unique_ptr<Decoder> createDecoder(Source* src, std::string* error) {
    Format f = sniffFormat(src);
    std::unique_ptr<Decoder> d;
    switch (f) {
        case Format::Wav: d = std::make_unique<WavDecoder>(); break;
        case Format::Flac: d = std::make_unique<FlacDecoder>(); break;
        case Format::Mp3: d = std::make_unique<Mp3Decoder>(); break;
        case Format::Mp4: {
            // AAC ou ALAC: olha o codec da faixa de áudio
            Mp4Demuxer probe;
            std::string e;
            if (probe.open(src, &e) && probe.codec == 0x616c6163 /* alac */) d = std::make_unique<AlacDecoder>();
            else d = std::make_unique<AacDecoder>(false);
            break;
        }
        case Format::Aac: d = std::make_unique<AacDecoder>(true); break;
        case Format::Wma: {
            AsfDemuxer probe;
            if (!probe.open(src,error)) return nullptr;
            if (probe.formatTag == 0x163) d = makeWmaLossless();
            else d = std::make_unique<WmaDecoder>();
            break;
        }
        case Format::Ape: d = std::make_unique<ApeDecoder>(); break;
        case Format::Matroska: {
            MatroskaDemuxer probe;
            if (!probe.open(src, error)) return nullptr;
            if (probe.codec == MatroskaDemuxer::Codec::Opus) d = std::make_unique<OpusDecoder>();
            else d = std::make_unique<VorbisDecoder>();
            break;
        }
        case Format::Ogg: {
            // Vorbis ou Opus: olha o 1º pacote
            uint8_t h[40] = {};
            src->seek(0);
            src->read(h, sizeof(h));
            int nseg = h[26];
            const uint8_t* p = h + 27 + nseg;
            if (27 + nseg + 8 <= (int)sizeof(h) && memcmp(p, "OpusHead", 8) == 0) {
                d = std::make_unique<OpusDecoder>();
                break;
            }
            d = std::make_unique<VorbisDecoder>();
            break;
        }
        case Format::Unknown:
            // Sem assinatura clara: tenta MP3 (alguns arquivos têm lixo no início).
            d = std::make_unique<Mp3Decoder>();
            break;
        default:
            *error = std::string("Formato ") + formatName(f) + " não suportado";
            return nullptr;
    }
    if (!d->open(src, error)) return nullptr;
    return d;
}

} // namespace pm
