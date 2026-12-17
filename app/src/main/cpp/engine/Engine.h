// PlayerMusica — motor de reprodução próprio.
#pragma once
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "AudioOutput.h"
#include "Decoder.h"
#include "Resampler.h"
#include "RingBuffer.h"

namespace pm {

enum EngineEvent {
    EVT_TRACK_STARTED = 1,   // token começou a soar (inclui transição gapless)
    EVT_COMPLETED = 2,       // fim da última faixa carregada
    EVT_ERROR = 3,           // token não pôde ser aberto/decodificado
    EVT_NEXT_READY = 4,      // próxima faixa pré-carregada
};

struct EngineCallbacks {
    std::function<void()> threadStart;
    std::function<void()> threadEnd;
    std::function<void(int type, int64_t token, const std::string& msg)> event;
};

using OutputFactory = std::function<std::unique_ptr<AudioOutput>()>;

class Engine {
public:
    Engine(int preferredRate, int framesPerBurst, OutputFactory primary, OutputFactory fallback, EngineCallbacks cb);
    ~Engine();

    // Todos os comandos são assíncronos (executados pela thread do motor).
    void load(int fd, int64_t token, int64_t startMs, bool play);
    void setNext(int fd, int64_t token);   // fd < 0 limpa a próxima
    void play();
    void pause();
    void seekTo(int64_t ms);
    void stop();
    void setVolume(float v) { volume_.store(v < 0 ? 0 : v > 1 ? 1 : v); }   // ducking

    int64_t positionMs();
    int64_t durationMs();
    int64_t currentToken();
    bool isPlaying() const { return playing_.load(); }
    std::string trackInfo();
    std::string outputName();

private:
    struct Track {
        std::unique_ptr<Source> src;
        std::unique_ptr<Decoder> dec;
        int64_t token = -1;
        std::string info;
    };
    struct Marker {
        int64_t ringPos = 0, srcFrame = 0, durationFrames = 0, token = -1;
        int srcRate = 44100;
        bool end = false;
        std::string info;
    };
    struct Command {
        enum Type { Load, SetNext, Play, Pause, Seek, Stop } type;
        int fd = -1;
        int64_t token = -1, ms = 0;
        bool play = false;
    };

    void post(Command c);
    void threadMain();
    void handle(Command& c);
    bool ensureOutput();
    void render(float* out, int frames);
    std::unique_ptr<Track> openTrack(int fd, int64_t token);
    void flushRing();
    void fadeOutAndHold();
    bool fillOnce();                // decodifica um bloco; false = nada a fazer
    void writePending();
    void pushMarker(const Track& t, int64_t srcFrame, bool end = false);
    void checkMarkers();
    const Marker* playedMarker(int64_t played) const;
    void reopenOutput();

    EngineCallbacks cb_;
    OutputFactory primaryFactory_, fallbackFactory_;
    int preferredRate_, framesPerBurst_;
    std::unique_ptr<AudioOutput> output_;
    int outRate_ = 48000;

    std::thread thread_;
    std::mutex cmdMutex_;
    std::condition_variable cv_;
    std::deque<Command> cmds_;
    bool quit_ = false;

    RingBuffer ring_;
    std::mutex flushMutex_;          // a callback usa try_lock
    std::atomic<float> targetGain_{1.f};
    std::atomic<float> volume_{1.f};
    float gain_ = 0.f;               // só a callback mexe
    std::atomic<bool> playing_{false};
    std::atomic<bool> outputStarted_{false};

    std::unique_ptr<Track> cur_, next_;
    std::unique_ptr<Track> prev_;    // faixa que ainda soa enquanto a próxima já decodifica
    void restorePrevIfAudible();
    bool endQueued_ = false;
    Resampler resampler_;
    std::vector<float> decBuf_, stereoBuf_, pending_;
    size_t pendingPos_ = 0;

    mutable std::mutex markerMutex_;
    std::deque<Marker> markers_;
    int64_t lastStartedToken_ = -1;
    bool completedSent_ = false;
};

} // namespace pm
