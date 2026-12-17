// PlayerMusica — ponte JNI entre o motor C++ e o Kotlin (NativeEngine.kt).
#include <jni.h>
#include <android/log.h>
#include "../engine/Engine.h"
#include "../engine/Decoder.h"

using namespace pm;

namespace {
JavaVM* gVm = nullptr;

struct Handle {
    std::unique_ptr<Engine> engine;
    jobject listener = nullptr;   // global ref
    jmethodID onEvent = nullptr;
    JNIEnv* threadEnv = nullptr;  // env da thread do motor
};

// NewStringUTF exige UTF-8 modificado válido (sem sequências de 4 bytes); texto
// vindo de arquivo corrompido derrubaria o app. Troca o que for inválido por '?'.
std::string safeUtf8(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    const auto* p = reinterpret_cast<const unsigned char*>(in.data());
    size_t n = in.size(), i = 0;
    while (i < n) {
        unsigned c = p[i];
        int len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 0;
        bool ok = len > 0 && i + len <= n && c != 0xC0 && c != 0xC1;
        for (int k = 1; ok && k < len; k++) ok = (p[i + k] & 0xC0) == 0x80;
        if (ok && len == 3) {
            unsigned cp = (c & 0x0F) << 12 | (p[i + 1] & 0x3F) << 6 | (p[i + 2] & 0x3F);
            ok = cp >= 0x800 && (cp < 0xD800 || cp > 0xDFFF);
        }
        if (ok) { out.append(in, i, (size_t)len); i += (size_t)len; }
        else { out.push_back('?'); i++; }
    }
    return out;
}
jstring str(JNIEnv* env, const std::string& s) { return env->NewStringUTF(safeUtf8(s).c_str()); }
Handle* H(jlong h) { return reinterpret_cast<Handle*>(h); }
} // namespace

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void*) {
    gVm = vm;
    return JNI_VERSION_1_6;
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_ionatas_playermusica_engine_NativeEngine_nativeCreate(JNIEnv* env, jobject thiz, jint apiLevel, jint rate, jint burst) {
    auto* h = new Handle();
    h->listener = env->NewGlobalRef(thiz);
    jclass cls = env->GetObjectClass(thiz);
    h->onEvent = env->GetMethodID(cls, "onNativeEvent", "(IJLjava/lang/String;)V");
    EngineCallbacks cb;
    cb.threadStart = [h] {
        JavaVMAttachArgs args{JNI_VERSION_1_6, "PMEngine", nullptr};
        gVm->AttachCurrentThread(&h->threadEnv, &args);
    };
    cb.threadEnd = [] { gVm->DetachCurrentThread(); };
    cb.event = [h](int type, int64_t token, const std::string& msg) {
        JNIEnv* e = h->threadEnv;
        if (!e) return;
        jstring m = e->NewStringUTF(safeUtf8(msg).c_str());
        e->CallVoidMethod(h->listener, h->onEvent, (jint)type, (jlong)token, m);
        if (e->ExceptionCheck()) e->ExceptionClear();
        e->DeleteLocalRef(m);
    };
    // AAudio no Android 8.0 (API 26) tem bugs conhecidos: lá usamos OpenSL ES.
    OutputFactory aaudio = [] { return createAAudioOutput(); };
    OutputFactory opensl = [] { return createOpenSLOutput(); };
    if (apiLevel >= 27)
        h->engine = std::make_unique<Engine>(0, burst, aaudio, opensl, cb);
    else
        h->engine = std::make_unique<Engine>(rate, burst, opensl, nullptr, cb);
    return reinterpret_cast<jlong>(h);
}

extern "C" JNIEXPORT void JNICALL
Java_com_ionatas_playermusica_engine_NativeEngine_nativeRelease(JNIEnv* env, jobject, jlong h) {
    Handle* p = H(h);
    p->engine.reset();             // junta a thread do motor
    env->DeleteGlobalRef(p->listener);
    delete p;
}

extern "C" JNIEXPORT void JNICALL
Java_com_ionatas_playermusica_engine_NativeEngine_nativeLoad(JNIEnv*, jobject, jlong h, jint fd, jlong token, jlong startMs, jboolean play) {
    H(h)->engine->load(fd, token, startMs, play);
}
extern "C" JNIEXPORT void JNICALL
Java_com_ionatas_playermusica_engine_NativeEngine_nativeSetNext(JNIEnv*, jobject, jlong h, jint fd, jlong token) {
    H(h)->engine->setNext(fd, token);
}
extern "C" JNIEXPORT void JNICALL
Java_com_ionatas_playermusica_engine_NativeEngine_nativePlay(JNIEnv*, jobject, jlong h) { H(h)->engine->play(); }
extern "C" JNIEXPORT void JNICALL
Java_com_ionatas_playermusica_engine_NativeEngine_nativePause(JNIEnv*, jobject, jlong h) { H(h)->engine->pause(); }
extern "C" JNIEXPORT void JNICALL
Java_com_ionatas_playermusica_engine_NativeEngine_nativeStop(JNIEnv*, jobject, jlong h) { H(h)->engine->stop(); }
extern "C" JNIEXPORT void JNICALL
Java_com_ionatas_playermusica_engine_NativeEngine_nativeSeek(JNIEnv*, jobject, jlong h, jlong ms) { H(h)->engine->seekTo(ms); }
extern "C" JNIEXPORT void JNICALL
Java_com_ionatas_playermusica_engine_NativeEngine_nativeSetVolume(JNIEnv*, jobject, jlong h, jfloat v) { H(h)->engine->setVolume(v); }
extern "C" JNIEXPORT jlong JNICALL
Java_com_ionatas_playermusica_engine_NativeEngine_nativePosition(JNIEnv*, jobject, jlong h) { return H(h)->engine->positionMs(); }
extern "C" JNIEXPORT jlong JNICALL
Java_com_ionatas_playermusica_engine_NativeEngine_nativeDuration(JNIEnv*, jobject, jlong h) { return H(h)->engine->durationMs(); }
extern "C" JNIEXPORT jlong JNICALL
Java_com_ionatas_playermusica_engine_NativeEngine_nativeCurrentToken(JNIEnv*, jobject, jlong h) { return H(h)->engine->currentToken(); }
extern "C" JNIEXPORT jboolean JNICALL
Java_com_ionatas_playermusica_engine_NativeEngine_nativeIsPlaying(JNIEnv*, jobject, jlong h) { return H(h)->engine->isPlaying(); }
extern "C" JNIEXPORT jstring JNICALL
Java_com_ionatas_playermusica_engine_NativeEngine_nativeTrackInfo(JNIEnv* env, jobject, jlong h) {
    std::string s = H(h)->engine->trackInfo();
    std::string o = H(h)->engine->outputName();
    if (!s.empty()) s += " • " + o;
    return str(env, s);
}

