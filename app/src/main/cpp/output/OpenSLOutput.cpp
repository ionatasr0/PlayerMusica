// PlayerMusica — saída via OpenSL ES (usada no Android 8.0, onde o AAudio é instável).
#include "../engine/AudioOutput.h"
#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>
#include <vector>
#include <atomic>

namespace pm {
namespace {

class OpenSLOutput final : public AudioOutput {
public:
    ~OpenSLOutput() override { close(); }

    bool open(int preferredRate, int framesPerBurst, RenderFn render) override {
        render_ = std::move(render);
        rate_ = preferredRate > 0 ? preferredRate : 48000;
        bufFrames_ = framesPerBurst > 0 ? framesPerBurst : 512;
        while (bufFrames_ < 1024) bufFrames_ *= 2;   // buffers maiores: menos wakeups
        if (slCreateEngine(&engineObj_, 0, nullptr, 0, nullptr, nullptr) != SL_RESULT_SUCCESS) return false;
        (*engineObj_)->Realize(engineObj_, SL_BOOLEAN_FALSE);
        SLEngineItf engine;
        (*engineObj_)->GetInterface(engineObj_, SL_IID_ENGINE, &engine);
        (*engine)->CreateOutputMix(engine, &mixObj_, 0, nullptr, nullptr);
        (*mixObj_)->Realize(mixObj_, SL_BOOLEAN_FALSE);

        SLDataLocator_AndroidSimpleBufferQueue locBq = {SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, kBuffers};
        SLDataFormat_PCM fmt = {SL_DATAFORMAT_PCM, 2, (SLuint32)rate_ * 1000, SL_PCMSAMPLEFORMAT_FIXED_16,
                                SL_PCMSAMPLEFORMAT_FIXED_16, SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT,
                                SL_BYTEORDER_LITTLEENDIAN};
        SLDataSource src = {&locBq, &fmt};
        SLDataLocator_OutputMix locMix = {SL_DATALOCATOR_OUTPUTMIX, mixObj_};
        SLDataSink sink = {&locMix, nullptr};
        const SLInterfaceID ids[2] = {SL_IID_BUFFERQUEUE, SL_IID_ANDROIDCONFIGURATION};
        const SLboolean req[2] = {SL_BOOLEAN_TRUE, SL_BOOLEAN_FALSE};
        if ((*engine)->CreateAudioPlayer(engine, &playerObj_, &src, &sink, 2, ids, req) != SL_RESULT_SUCCESS) { close(); return false; }
        SLAndroidConfigurationItf cfg;
        if ((*playerObj_)->GetInterface(playerObj_, SL_IID_ANDROIDCONFIGURATION, &cfg) == SL_RESULT_SUCCESS) {
            SLint32 type = SL_ANDROID_STREAM_MEDIA;
            (*cfg)->SetConfiguration(cfg, SL_ANDROID_KEY_STREAM_TYPE, &type, sizeof(type));
        }
        if ((*playerObj_)->Realize(playerObj_, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) { close(); return false; }
        (*playerObj_)->GetInterface(playerObj_, SL_IID_PLAY, &play_);
        (*playerObj_)->GetInterface(playerObj_, SL_IID_BUFFERQUEUE, &bq_);
        (*bq_)->RegisterCallback(bq_, &OpenSLOutput::bqCb, this);
        floatBuf_.assign((size_t)bufFrames_ * 2, 0.f);
        for (auto& b : pcm_) b.assign((size_t)bufFrames_ * 2, 0);
        primed_ = false;
        return true;
    }

    void close() override {
        if (playerObj_) { (*playerObj_)->Destroy(playerObj_); playerObj_ = nullptr; play_ = nullptr; bq_ = nullptr; }
        if (mixObj_) { (*mixObj_)->Destroy(mixObj_); mixObj_ = nullptr; }
        if (engineObj_) { (*engineObj_)->Destroy(engineObj_); engineObj_ = nullptr; }
    }

    bool start() override {
        if (!play_) return false;
        if (!primed_) {   // enfileira os buffers iniciais
            for (int i = 0; i < kBuffers; i++) enqueueNext();
            primed_ = true;
        }
        return (*play_)->SetPlayState(play_, SL_PLAYSTATE_PLAYING) == SL_RESULT_SUCCESS;
    }
    bool pause() override { return play_ && (*play_)->SetPlayState(play_, SL_PLAYSTATE_PAUSED) == SL_RESULT_SUCCESS; }
    int sampleRate() const override { return rate_; }
    int64_t latencyFrames() override { return (int64_t)bufFrames_ * kBuffers; }
    const char* name() const override { return "OpenSL ES"; }

private:
    static constexpr int kBuffers = 3;
    static void bqCb(SLAndroidSimpleBufferQueueItf, void* ctx) { static_cast<OpenSLOutput*>(ctx)->enqueueNext(); }

    void enqueueNext() {
        render_(floatBuf_.data(), bufFrames_);
        auto& out = pcm_[cur_];
        for (size_t i = 0; i < out.size(); i++) {
            float v = floatBuf_[i] * 32767.f;
            out[i] = (int16_t)(v > 32767.f ? 32767 : v < -32768.f ? -32768 : (int)v);
        }
        (*bq_)->Enqueue(bq_, out.data(), (SLuint32)(out.size() * sizeof(int16_t)));
        cur_ = (cur_ + 1) % kBuffers;
    }

    RenderFn render_;
    int rate_ = 48000, bufFrames_ = 1024, cur_ = 0;
    bool primed_ = false;
    SLObjectItf engineObj_ = nullptr, mixObj_ = nullptr, playerObj_ = nullptr;
    SLPlayItf play_ = nullptr;
    SLAndroidSimpleBufferQueueItf bq_ = nullptr;
    std::vector<float> floatBuf_;
    std::vector<int16_t> pcm_[kBuffers];
};

} // namespace

std::unique_ptr<AudioOutput> createOpenSLOutput() { return std::make_unique<OpenSLOutput>(); }

} // namespace pm
