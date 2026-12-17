// PlayerMusica — saída via AAudio (Android 8.1+).
#include "../engine/AudioOutput.h"
#include <aaudio/AAudio.h>
#include <dlfcn.h>
#include <atomic>
#include <ctime>
#include <android/log.h>

#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, "PMEngine", __VA_ARGS__)

namespace pm {
namespace {

// Funções de API 28 resolvidas em tempo de execução (minSdk = 26).
typedef void (*SetUsageFn)(AAudioStreamBuilder*, int32_t);
typedef void (*SetContentTypeFn)(AAudioStreamBuilder*, int32_t);

class AAudioOutput final : public AudioOutput {
public:
    ~AAudioOutput() override { close(); }

    bool open(int preferredRate, int framesPerBurst, RenderFn render) override {
        render_ = std::move(render);
        disconnected_ = false;
        AAudioStreamBuilder* b = nullptr;
        if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return false;
        AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
        AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
        AAudioStreamBuilder_setChannelCount(b, 2);
        AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
        // Música: prioriza bateria (buffers maiores) em vez de latência mínima.
        AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_POWER_SAVING);
        if (preferredRate > 0) AAudioStreamBuilder_setSampleRate(b, preferredRate);
        void* lib = dlopen("libaaudio.so", RTLD_NOW);
        if (lib) {
            auto setUsage = (SetUsageFn)dlsym(lib, "AAudioStreamBuilder_setUsage");
            auto setContent = (SetContentTypeFn)dlsym(lib, "AAudioStreamBuilder_setContentType");
            if (setUsage) setUsage(b, 1 /* AAUDIO_USAGE_MEDIA */);
            if (setContent) setContent(b, 2 /* AAUDIO_CONTENT_TYPE_MUSIC */);
        }
        AAudioStreamBuilder_setDataCallback(b, &AAudioOutput::dataCb, this);
        AAudioStreamBuilder_setErrorCallback(b, &AAudioOutput::errorCb, this);
        aaudio_result_t r = AAudioStreamBuilder_openStream(b, &stream_);
        AAudioStreamBuilder_delete(b);
        if (r != AAUDIO_OK) { LOGW("AAudio open falhou: %s", AAudio_convertResultToText(r)); stream_ = nullptr; return false; }
        rate_ = AAudioStream_getSampleRate(stream_);
        // buffer de ~2 bursts evita underruns sem latência excessiva
        int32_t burst = AAudioStream_getFramesPerBurst(stream_);
        if (burst > 0) AAudioStream_setBufferSizeInFrames(stream_, burst * 4);
        (void)framesPerBurst;
        return true;
    }

    void close() override {
        if (stream_) {
            AAudioStream_requestStop(stream_);
            AAudioStream_close(stream_);
            stream_ = nullptr;
        }
    }
    bool start() override { return stream_ && AAudioStream_requestStart(stream_) == AAUDIO_OK; }
    bool pause() override { return stream_ && AAudioStream_requestPause(stream_) == AAUDIO_OK; }
    int sampleRate() const override { return rate_; }
    bool disconnected() const override { return disconnected_.load(); }
    const char* name() const override { return "AAudio"; }

    int64_t latencyFrames() override {
        if (!stream_) return -1;
        int64_t framePos = 0, timeNs = 0;
        if (AAudioStream_getTimestamp(stream_, CLOCK_MONOTONIC, &framePos, &timeNs) != AAUDIO_OK) return -1;
        timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        int64_t now = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
        int64_t presented = framePos + (now - timeNs) * rate_ / 1000000000LL;
        int64_t written = AAudioStream_getFramesWritten(stream_);
        int64_t lat = written - presented;
        return lat < 0 ? 0 : lat;
    }

private:
    static aaudio_data_callback_result_t dataCb(AAudioStream*, void* user, void* audio, int32_t frames) {
        auto* self = static_cast<AAudioOutput*>(user);
        self->render_(static_cast<float*>(audio), frames);
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    static void errorCb(AAudioStream*, void* user, aaudio_result_t error) {
        auto* self = static_cast<AAudioOutput*>(user);
        if (error == AAUDIO_ERROR_DISCONNECTED) self->disconnected_ = true;
    }

    AAudioStream* stream_ = nullptr;
    RenderFn render_;
    int rate_ = 48000;
    std::atomic<bool> disconnected_{false};
};

} // namespace

std::unique_ptr<AudioOutput> createAAudioOutput() { return std::make_unique<AAudioOutput>(); }

} // namespace pm
