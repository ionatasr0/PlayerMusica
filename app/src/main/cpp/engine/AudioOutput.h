// PlayerMusica — saída de áudio (abstração sobre AAudio / OpenSL ES / testes).
#pragma once
#include <cstdint>
#include <functional>
#include <memory>

namespace pm {

class AudioOutput {
public:
    // Preenche `frames` frames estéreo float intercalados.
    using RenderFn = std::function<void(float* out, int frames)>;
    virtual ~AudioOutput() = default;
    virtual bool open(int preferredRate, int framesPerBurst, RenderFn render) = 0;
    virtual void close() = 0;
    virtual bool start() = 0;
    virtual bool pause() = 0;
    virtual int sampleRate() const = 0;
    // Frames ainda no pipeline do dispositivo (escritos mas não tocados). -1 = desconhecido.
    virtual int64_t latencyFrames() { return -1; }
    // true quando o dispositivo caiu (fone removido, BT desconectou) e precisa reabrir.
    virtual bool disconnected() const { return false; }
    virtual const char* name() const = 0;
};

std::unique_ptr<AudioOutput> createAAudioOutput();
std::unique_ptr<AudioOutput> createOpenSLOutput();

} // namespace pm
