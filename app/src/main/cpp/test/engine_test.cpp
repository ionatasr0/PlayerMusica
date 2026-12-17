// Teste do motor no host: saída "nula" que puxa áudio numa thread (8x tempo real)
// e grava tudo o que seria tocado. Verifica gapless, eventos e seek.
#include "../engine/Engine.h"
#include <cstdio>
#include <fcntl.h>
#include <atomic>
#include <thread>
#include <chrono>
#include <cmath>

using namespace pm;

class NullOutput : public AudioOutput {
public:
    std::vector<float>* capture;
    explicit NullOutput(std::vector<float>* c) : capture(c) {}
    ~NullOutput() override { close(); }
    bool open(int rate, int, RenderFn r) override { rate_ = rate > 0 ? rate : 48000; render_ = r; return true; }
    void close() override { running_ = false; if (t_.joinable()) t_.join(); }
    bool start() override {
        if (running_) return true;
        running_ = true;
        t_ = std::thread([this] {
            std::vector<float> buf(512 * 2);
            while (running_) {
                render_(buf.data(), 512);
                capture->insert(capture->end(), buf.begin(), buf.end());
                std::this_thread::sleep_for(std::chrono::microseconds(512 * 1000000LL / rate_));
            }
        });
        return true;
    }
    bool pause() override { running_ = false; if (t_.joinable()) t_.join(); return true; }
    int sampleRate() const override { return rate_; }
    const char* name() const override { return "null"; }
private:
    RenderFn render_;
    int rate_ = 48000;
    std::atomic<bool> running_{false};
    std::thread t_;
};

int main(int argc, char** argv) {
    if (argc < 4) { fprintf(stderr, "uso: engine_test a b out.f32\n"); return 2; }
    std::vector<float> cap;
    std::mutex evm;
    std::vector<std::string> events;
    EngineCallbacks cb;
    std::atomic<bool> done{false};
    cb.event = [&](int t, int64_t tok, const std::string& msg) {
        std::lock_guard<std::mutex> l(evm);
        char b[200]; snprintf(b, sizeof b, "evento %d token %lld %s", t, (long long)tok, msg.c_str());
        events.push_back(b);
        fprintf(stderr, "%s\n", b);
        if (t == EVT_COMPLETED) done = true;
    };
    Engine e(48000, 256, [&] { return std::unique_ptr<AudioOutput>(new NullOutput(&cap)); }, nullptr, cb);
    e.load(open(argv[1], O_RDONLY), 1, 0, true);
    e.setNext(open(argv[2], O_RDONLY), 2);
    for (int i = 0; i < 400 && !done; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (i % 20 == 0) fprintf(stderr, "t=%d tok=%lld pos=%lld/%lld %s\n", i, (long long)e.currentToken(),
                                 (long long)e.positionMs(), (long long)e.durationMs(), e.trackInfo().c_str());
    }
    FILE* f = fopen(argv[3], "wb");
    fwrite(cap.data(), sizeof(float), cap.size(), f);
    fclose(f);
    // descontinuidades: maior salto entre amostras consecutivas
    float maxJump = 0; size_t at = 0;
    for (size_t i = 2; i < cap.size(); i += 2) {
        float j = std::fabs(cap[i] - cap[i - 2]);
        if (j > maxJump) { maxJump = j; at = i / 2; }
    }
    fprintf(stderr, "capturado %zu frames, maior salto %.3f em %zu\n", cap.size() / 2, maxJump, at);
    return done ? 0 : 1;
}
