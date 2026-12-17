// PlayerMusica — motor de reprodução próprio: thread de decodificação → resampler →
// ring buffer sem locks → callback de áudio. Gapless entre faixas.
#include "Engine.h"
#include <cmath>
#include <cstdio>
#include <chrono>

namespace pm {

namespace {
constexpr int kChunk = 2048;            // frames decodificados por bloco
constexpr double kRingSeconds = 1.0;
constexpr double kFadeSeconds = 0.012;
}

Engine::Engine(int preferredRate, int framesPerBurst, OutputFactory primary, OutputFactory fallback, EngineCallbacks cb)
    : cb_(std::move(cb)), primaryFactory_(std::move(primary)), fallbackFactory_(std::move(fallback)),
      preferredRate_(preferredRate), framesPerBurst_(framesPerBurst) {
    decBuf_.resize((size_t)kChunk * 8);
    stereoBuf_.reserve(kChunk * 2);
    pending_.reserve(kChunk * 4);
    thread_ = std::thread(&Engine::threadMain, this);
}

Engine::~Engine() {
    {
        std::lock_guard<std::mutex> l(cmdMutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void Engine::post(Command c) {
    {
        std::lock_guard<std::mutex> l(cmdMutex_);
        cmds_.push_back(c);
    }
    cv_.notify_all();
}

void Engine::load(int fd, int64_t token, int64_t startMs, bool play) { post({Command::Load, fd, token, startMs, play}); }
void Engine::setNext(int fd, int64_t token) { post({Command::SetNext, fd, token, 0, false}); }
void Engine::play() { playing_ = true; post({Command::Play}); }
void Engine::pause() { playing_ = false; post({Command::Pause}); }
void Engine::seekTo(int64_t ms) { post({Command::Seek, -1, -1, ms, false}); }
void Engine::stop() { playing_ = false; post({Command::Stop}); }

// ------------------------------------------------------------------ saída
bool Engine::ensureOutput() {
    if (output_) return true;
    auto render = [this](float* out, int frames) { this->render(out, frames); };
    for (auto* f : {&primaryFactory_, &fallbackFactory_}) {
        if (!*f) continue;
        auto o = (*f)();
        if (o && o->open(preferredRate_, framesPerBurst_, render)) {
            output_ = std::move(o);
            outRate_ = output_->sampleRate();
            ring_.init((int)(outRate_ * kRingSeconds));
            return true;
        }
    }
    return false;
}

void Engine::render(float* out, int frames) {
    std::unique_lock<std::mutex> lock(flushMutex_, std::try_to_lock);
    if (!lock.owns_lock()) { memset(out, 0, sizeof(float) * 2 * frames); return; }
    const float target = targetGain_.load(std::memory_order_relaxed) * volume_.load(std::memory_order_relaxed);
    if (gain_ == 0.f && target == 0.f) {   // pausado/segurando: não consome o ring
        memset(out, 0, sizeof(float) * 2 * frames);
        return;
    }
    int got = ring_.read(out, frames);
    if (got < frames) memset(out + (size_t)got * 2, 0, sizeof(float) * 2 * (frames - got));
    const float step = 1.f / (float)(kFadeSeconds * outRate_);
    for (int i = 0; i < frames; i++) {
        if (gain_ < target) gain_ = std::min(target, gain_ + step);
        else if (gain_ > target) gain_ = std::max(target, gain_ - step);
        float l = out[i * 2] * gain_, r = out[i * 2 + 1] * gain_;
        out[i * 2] = l > 1.f ? 1.f : l < -1.f ? -1.f : l;
        out[i * 2 + 1] = r > 1.f ? 1.f : r < -1.f ? -1.f : r;
    }
}

void Engine::fadeOutAndHold() {
    if (!outputStarted_) { targetGain_ = 0.f; return; }
    targetGain_ = 0.f;
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
}

void Engine::flushRing() {
    {
        std::lock_guard<std::mutex> l(flushMutex_);
        ring_.dropAll();
    }
    pending_.clear(); pendingPos_ = 0;
    std::lock_guard<std::mutex> l(markerMutex_);
    markers_.clear();
}

void Engine::reopenOutput() {
    // Dispositivo caiu (fone/BT): reabre; se a taxa mudou, reposiciona a faixa atual.
    int64_t pos = positionMs();
    int64_t tok = currentToken();
    bool wasStarted = outputStarted_;
    if (output_) output_->close();
    output_.reset();
    outputStarted_ = false;
    int oldRate = outRate_;
    if (!ensureOutput()) return;
    (void)oldRate;
    restorePrevIfAudible();
    {
        if (cur_ && cur_->dec) {
            const auto& in = cur_->dec->info();
            int64_t frame = (cur_->token == tok) ? pos * in.sampleRate / 1000 : 0;
            cur_->dec->seek(frame);
            flushRing();
            resampler_.configure(in.sampleRate, outRate_);
            pushMarker(*cur_, frame);
            endQueued_ = false;
        }
    }
    if (wasStarted && playing_) {
        targetGain_ = 1.f;
        outputStarted_ = output_->start();
    }
}

// ------------------------------------------------------------------ faixas
std::unique_ptr<Engine::Track> Engine::openTrack(int fd, int64_t token) {
    auto t = std::make_unique<Track>();
    t->token = token;
    t->src = std::make_unique<FdSource>(fd, true);
    std::string err;
    t->dec = createDecoder(t->src.get(), &err);
    if (!t->dec) {
        if (cb_.event) cb_.event(EVT_ERROR, token, err.empty() ? "não foi possível abrir" : err);
        return nullptr;
    }
    const auto& in = t->dec->info();
    if (in.channels < 1 || in.channels > 8 || in.sampleRate < 1000 || in.sampleRate > 768000) {
        if (cb_.event) cb_.event(EVT_ERROR, token, "Formato PCM inválido");
        return nullptr;
    }
    char buf[160];
    if (in.bitsPerSample > 0)
        snprintf(buf, sizeof buf, "%s • %.1f kHz • %d bits • %d kbps", in.codec.c_str(), in.sampleRate / 1000.0, in.bitsPerSample, in.bitrateKbps);
    else
        snprintf(buf, sizeof buf, "%s • %.1f kHz • %d kbps", in.codec.c_str(), in.sampleRate / 1000.0, in.bitrateKbps);
    t->info = buf;
    return t;
}

void Engine::pushMarker(const Track& t, int64_t srcFrame, bool end) {
    Marker m;
    m.ringPos = ring_.writeCount() + (int64_t)(pending_.size() - pendingPos_) / 2;
    // Na transição contínua ainda há quadros da faixa anterior no filtro.
    m.ringPos += resampler_.delayedFrames();
    m.srcFrame = srcFrame;
    m.token = t.token;
    m.end = end;
    m.info = t.info;
    if (t.dec) {
        m.srcRate = t.dec->info().sampleRate;
        m.durationFrames = std::max<int64_t>(0, t.dec->info().totalFrames);
    }
    std::lock_guard<std::mutex> l(markerMutex_);
    markers_.push_back(m);
}

const Engine::Marker* Engine::playedMarker(int64_t played) const {
    const Marker* best = nullptr;
    for (const auto& m : markers_) {
        if (m.ringPos <= played) best = &m;
        else break;
    }
    if (!best && !markers_.empty()) best = &markers_.front();
    return best;
}

int64_t Engine::positionMs() {
    std::lock_guard<std::mutex> l(markerMutex_);
    int64_t played = ring_.readCount();
    const Marker* m = playedMarker(played);
    if (!m) return 0;
    if (m->end) {   // terminou: mostra o fim da faixa anterior
        for (auto it = markers_.rbegin(); it != markers_.rend(); ++it)
            if (!it->end) return it->durationFrames * 1000 / std::max(1, it->srcRate);
        return 0;
    }
    int64_t f = m->srcFrame + std::max<int64_t>(0, played - m->ringPos) * m->srcRate / std::max(1, outRate_);
    if (m->durationFrames > 0) f = std::min(f, m->durationFrames);
    return f * 1000 / std::max(1, m->srcRate);
}

int64_t Engine::durationMs() {
    std::lock_guard<std::mutex> l(markerMutex_);
    const Marker* m = playedMarker(ring_.readCount());
    if (!m) return 0;
    if (m->end) {
        for (auto it = markers_.rbegin(); it != markers_.rend(); ++it)
            if (!it->end) return it->durationFrames * 1000 / std::max(1, it->srcRate);
        return 0;
    }
    return m->durationFrames * 1000 / std::max(1, m->srcRate);
}

int64_t Engine::currentToken() {
    std::lock_guard<std::mutex> l(markerMutex_);
    const Marker* m = playedMarker(ring_.readCount());
    if (!m) return -1;
    if (m->end) {
        for (auto it = markers_.rbegin(); it != markers_.rend(); ++it)
            if (!it->end) return it->token;
    }
    return m->token;
}

std::string Engine::trackInfo() {
    std::lock_guard<std::mutex> l(markerMutex_);
    const Marker* m = playedMarker(ring_.readCount());
    if (m && m->end) {
        for (auto it = markers_.rbegin(); it != markers_.rend(); ++it)
            if (!it->end) return it->info;
    }
    return m ? m->info : std::string();
}

std::string Engine::outputName() { return output_ ? output_->name() : "—"; }

// ------------------------------------------------------------------ comandos
void Engine::handle(Command& c) {
    switch (c.type) {
        case Command::Load: {
            fadeOutAndHold();
            next_.reset();
            prev_.reset();
            cur_ = openTrack(c.fd, c.token);
            flushRing();
            endQueued_ = false;
            completedSent_ = false;
            lastStartedToken_ = -1;
            if (!cur_) { playing_ = false; if (output_ && outputStarted_) { output_->pause(); outputStarted_ = false; } return; }
            ensureOutput();
            const auto& in = cur_->dec->info();
            int64_t frame = c.ms * in.sampleRate / 1000;
            if (frame > 0) cur_->dec->seek(frame);
            resampler_.configure(in.sampleRate, outRate_);
            pushMarker(*cur_, frame);
            if (c.play) playing_ = true;
            // pré-enche um pouco antes de soltar o áudio
            for (int i = 0; i < 4 && fillOnce(); i++) {}
            if (playing_) {
                targetGain_ = 1.f;
                if (output_ && !outputStarted_) outputStarted_ = output_->start();
            } else {
                targetGain_ = 0.f;
                if (output_ && outputStarted_) { output_->pause(); outputStarted_ = false; }
            }
            break;
        }
        case Command::SetNext: {
            next_.reset();
            if (c.fd >= 0) {
                next_ = openTrack(c.fd, c.token);
                // A leitura pode ter acabado antes de a fila enviar a próxima faixa.
                if (next_ && endQueued_ && !completedSent_ && cur_) {
                    std::lock_guard<std::mutex> guard(markerMutex_);
                    if (!markers_.empty() && markers_.back().end &&
                        markers_.back().token == cur_->token) {
                        markers_.pop_back();
                        endQueued_ = false;
                    }
                }
                if (next_ && cb_.event) cb_.event(EVT_NEXT_READY, c.token, "");
            }
            break;
        }
        case Command::Play: {
            if (!cur_) { playing_ = false; break; }
            if (!ensureOutput()) { playing_ = false; break; }
            if (endQueued_ && ring_.available() == 0) {   // terminou: recomeça a faixa
                cur_->dec->seek(0);
                flushRing();
                resampler_.configure(cur_->dec->info().sampleRate, outRate_);
                pushMarker(*cur_, 0);
                endQueued_ = false;
                completedSent_ = false;
            }
            targetGain_ = 1.f;
            if (!outputStarted_) outputStarted_ = output_->start();
            break;
        }
        case Command::Pause: {
            if (output_ && outputStarted_) {
                targetGain_ = 0.f;
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
                output_->pause();
                outputStarted_ = false;
            }
            break;
        }
        case Command::Seek: {
            if (!cur_) break;
            fadeOutAndHold();
            restorePrevIfAudible();
            const auto& in = cur_->dec->info();
            int64_t frame = std::max<int64_t>(0, c.ms) * in.sampleRate / 1000;
            if (in.totalFrames > 0) frame = std::min(frame, in.totalFrames);
            cur_->dec->seek(frame);
            flushRing();
            resampler_.configure(in.sampleRate, outRate_);
            pushMarker(*cur_, frame);
            endQueued_ = false;
            completedSent_ = false;
            for (int i = 0; i < 4 && fillOnce(); i++) {}
            if (playing_) targetGain_ = 1.f;
            break;
        }
        case Command::Stop: {
            fadeOutAndHold();
            if (output_ && outputStarted_) { output_->pause(); outputStarted_ = false; }
            cur_.reset(); next_.reset(); prev_.reset();
            flushRing();
            endQueued_ = false;
            break;
        }
    }
}

// ------------------------------------------------------------------ decodificação
void Engine::writePending() {
    if (pendingPos_ >= pending_.size()) return;
    int frames = (int)((pending_.size() - pendingPos_) / 2);
    int w = ring_.write(pending_.data() + pendingPos_, frames);
    pendingPos_ += (size_t)w * 2;
    if (pendingPos_ >= pending_.size()) { pending_.clear(); pendingPos_ = 0; }
}

bool Engine::fillOnce() {
    writePending();
    if (pendingPos_ < pending_.size()) return false;           // ring cheio
    if (!cur_ || endQueued_ || !output_) return false;
    if (ring_.space() < kChunk) return false;

    const auto& in = cur_->dec->info();
    const int ch = in.channels;
    int n = cur_->dec->read(decBuf_.data(), kChunk);
    if (n > 0 && ch == 2) {
        // O ring tem espaço para o bloco. Nenhuma cópia intermediária em taxa nativa.
        if (resampler_.passthrough()) ring_.write(decBuf_.data(), n);
        else {
            resampler_.process(decBuf_.data(), n, pending_);
            writePending();
        }
        return true;
    }
    if (n > 0) {
        stereoBuf_.resize((size_t)n * 2);
        float* s = stereoBuf_.data();
        const float* d = decBuf_.data();
        if (ch == 1) {
            for (int i = 0; i < n; i++) s[i * 2] = s[i * 2 + 1] = d[i];
        } else {
            // downmix simples: FL FR FC LFE BL BR ... → estéreo
            const float c = 0.7071f;
            for (int i = 0; i < n; i++) {
                const float* f = d + (size_t)i * ch;
                float l = f[0], r = f[1];
                if (ch >= 3) { l += c * f[2]; r += c * f[2]; }
                for (int k = 4; k < ch; k++) { if (k % 2 == 0) l += c * f[k]; else r += c * f[k]; }
                s[i * 2] = l * 0.6f; s[i * 2 + 1] = r * 0.6f;
            }
        }
        resampler_.process(s, n, pending_);
        writePending();
        return true;
    }
    if (n < 0 && cb_.event) cb_.event(EVT_ERROR, cur_->token, "Falha na leitura do áudio");
    // fim da faixa atual
    if (next_) {
        int newRate = next_->dec->info().sampleRate;
        if (newRate != resampler_.inRate()) {
            resampler_.drain(pending_);
            resampler_.configure(newRate, outRate_);
        }
        prev_ = std::move(cur_);
        cur_ = std::move(next_);
        pushMarker(*cur_, 0);
        return true;
    }
    resampler_.drain(pending_);
    writePending();
    pushMarker(*cur_, 0, true);
    endQueued_ = true;
    return false;
}

// Se a faixa audível ainda é a anterior (transição gapless em andamento), volta a
// decodificá-la e devolve a atual para a posição de "próxima".
void Engine::restorePrevIfAudible() {
    if (!prev_ || !cur_) return;
    if (currentToken() != prev_->token) return;
    cur_->dec->seek(0);
    next_ = std::move(cur_);
    cur_ = std::move(prev_);
    endQueued_ = false;
}

void Engine::checkMarkers() {
    int64_t played = ring_.readCount();
    std::vector<std::pair<int, int64_t>> events;
    {
        std::lock_guard<std::mutex> l(markerMutex_);
        // remove marcadores já superados (mantém o atual)
        while (markers_.size() > 1 && markers_[1].ringPos <= played) markers_.pop_front();
        if (prev_ && !markers_.empty() && markers_.front().token != prev_->token) prev_.reset();
        if (!markers_.empty()) {
            const Marker& m = markers_.front();
            if (m.ringPos <= played || markers_.size() == 1) {
                if (m.end) {
                    if (!completedSent_ && m.ringPos <= played) { completedSent_ = true; events.push_back({EVT_COMPLETED, m.token}); }
                } else if (m.token != lastStartedToken_) {
                    lastStartedToken_ = m.token;
                    events.push_back({EVT_TRACK_STARTED, m.token});
                }
            }
        }
    }
    for (auto& e : events) {
        if (e.first == EVT_COMPLETED) {
            playing_ = false;
            if (output_ && outputStarted_) {
                targetGain_ = 0.f;
                output_->pause();
                outputStarted_ = false;
            }
        }
        if (cb_.event) cb_.event(e.first, e.second, "");
    }
}

void Engine::threadMain() {
    if (cb_.threadStart) cb_.threadStart();
    std::unique_lock<std::mutex> lock(cmdMutex_);
    while (!quit_) {
        while (!cmds_.empty()) {
            Command c = cmds_.front();
            cmds_.pop_front();
            lock.unlock();
            handle(c);
            lock.lock();
        }
        lock.unlock();
        if (output_ && output_->disconnected()) reopenOutput();
        int budget = 16;   // limita o trabalho por volta para responder a comandos
        while (budget-- > 0 && fillOnce()) {
            std::lock_guard<std::mutex> l(cmdMutex_);
            if (!cmds_.empty()) break;
        }
        checkMarkers();
        // Dorme proporcionalmente ao áudio em buffer (economia de bateria).
        int waitMs = 200;
        if (cur_ && !endQueued_ && output_) {
            int avail = ring_.available();
            int half = ring_.capacity() / 2;
            waitMs = avail > half ? (int)((int64_t)(avail - half) * 1000 / std::max(1, outRate_)) : 2;
            waitMs = std::max(2, std::min(waitMs, 200));
        }
        if (outputStarted_) {
            // acorda a tempo de anunciar a próxima transição de faixa
            std::lock_guard<std::mutex> l(markerMutex_);
            int64_t played = ring_.readCount();
            for (const auto& m : markers_) {
                if (m.ringPos > played) {
                    int ms = (int)((m.ringPos - played) * 1000 / std::max(1, outRate_));
                    waitMs = std::max(2, std::min(waitMs, ms + 1));
                    break;
                }
            }
        } else if (!cur_ || endQueued_) {
            waitMs = 500;
        }
        lock.lock();
        if (quit_) break;
        if (cmds_.empty()) cv_.wait_for(lock, std::chrono::milliseconds(waitMs));
    }
    lock.unlock();
    if (output_) { output_->close(); output_.reset(); }
    cur_.reset(); next_.reset(); prev_.reset();
    if (cb_.threadEnd) cb_.threadEnd();
}

} // namespace pm
