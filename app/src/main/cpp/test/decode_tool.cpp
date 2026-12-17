// Ferramenta de teste no host (Linux): decodifica um arquivo para float32 bruto
// e opcionalmente testa seek. Não entra no APK.
//   decode_tool <arquivo> <saida.f32> [seekFrame]
#include "../engine/Decoder.h"
#include <cstdio>
#include <fcntl.h>
#include <chrono>

int main(int argc, char** argv) {
    if (argc < 3) { fprintf(stderr, "uso: %s in out.f32 [seekFrame]\n", argv[0]); return 2; }
    int fd = open(argv[1], O_RDONLY);
    if (fd < 0) { perror("open"); return 1; }
    pm::FdSource src(fd);
    std::string err;
    auto t0 = std::chrono::steady_clock::now();
    auto dec = pm::createDecoder(&src, &err);
    if (!dec) { fprintf(stderr, "erro: %s\n", err.c_str()); return 1; }
    const auto& in = dec->info();
    fprintf(stderr, "%s %d Hz %d ch %d bits, %lld frames, %d kbps\n", in.codec.c_str(), in.sampleRate,
            in.channels, in.bitsPerSample, (long long)in.totalFrames, in.bitrateKbps);
    if (argc > 3 && !dec->seek(atoll(argv[3]))) {
        fprintf(stderr, "seek falhou\n");
        return 1;
    }
    FILE* out = fopen(argv[2], "wb");
    if (!out) { perror("fopen"); return 1; }
    std::vector<float> buf(4096 * in.channels);
    long long total = 0;
    int n;
    while ((n = dec->read(buf.data(), 4096)) > 0) {
        if (fwrite(buf.data(), sizeof(float) * in.channels, n, out) != (size_t)n) {
            perror("fwrite");
            fclose(out);
            return 1;
        }
        total += n;
    }
    if (fclose(out) != 0) { perror("fclose"); return 1; }
    if (n < 0) { fprintf(stderr, "erro de leitura\n"); return 1; }
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    fprintf(stderr, "decodificados %lld frames em %.1f ms (%.0fx tempo real)\n", total, ms,
            total / (double)in.sampleRate * 1000.0 / ms);
    return 0;
}
