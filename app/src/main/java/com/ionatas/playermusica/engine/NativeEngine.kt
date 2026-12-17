package com.ionatas.playermusica.engine

import android.os.Handler
import android.os.Looper

/**
 * Wrapper Kotlin do motor de áudio próprio (C++). Toda decodificação e saída
 * de áudio acontecem no código nativo; aqui só passam comandos e eventos.
 */
class NativeEngine(apiLevel: Int, nativeRate: Int, framesPerBurst: Int) {

    interface Listener {
        fun onTrackStarted(token: Long)
        fun onCompleted(token: Long)
        fun onError(token: Long, message: String)
        fun onNextReady(token: Long) {}
    }

    var listener: Listener? = null
    private val main = Handler(Looper.getMainLooper())
    private var handle: Long = nativeCreate(apiLevel, nativeRate, framesPerBurst)

    /** O fd passa a pertencer ao motor (ele fecha). */
    fun load(fd: Int, token: Long, startMs: Long, play: Boolean) = nativeLoad(handle, fd, token, startMs, play)
    fun setNext(fd: Int, token: Long) = nativeSetNext(handle, fd, token)
    fun clearNext() = nativeSetNext(handle, -1, -1)
    fun play() = nativePlay(handle)
    fun pause() = nativePause(handle)
    fun stop() = nativeStop(handle)
    fun seekTo(ms: Long) = nativeSeek(handle, ms)
    fun setVolume(v: Float) = nativeSetVolume(handle, v)
    val positionMs: Long get() = nativePosition(handle)
    val durationMs: Long get() = nativeDuration(handle)
    val currentToken: Long get() = nativeCurrentToken(handle)
    val isPlaying: Boolean get() = nativeIsPlaying(handle)
    val trackInfo: String get() = nativeTrackInfo(handle)

    fun release() {
        if (handle != 0L) nativeRelease(handle)
        handle = 0L
    }

    // Chamado pela thread nativa do motor.
    @Suppress("unused")
    private fun onNativeEvent(type: Int, token: Long, message: String) {
        main.post {
            val l = listener ?: return@post
            when (type) {
                1 -> l.onTrackStarted(token)
                2 -> l.onCompleted(token)
                3 -> l.onError(token, message)
                4 -> l.onNextReady(token)
            }
        }
    }

    private external fun nativeCreate(apiLevel: Int, rate: Int, burst: Int): Long
    private external fun nativeRelease(h: Long)
    private external fun nativeLoad(h: Long, fd: Int, token: Long, startMs: Long, play: Boolean)
    private external fun nativeSetNext(h: Long, fd: Int, token: Long)
    private external fun nativePlay(h: Long)
    private external fun nativePause(h: Long)
    private external fun nativeStop(h: Long)
    private external fun nativeSeek(h: Long, ms: Long)
    private external fun nativeSetVolume(h: Long, v: Float)
    private external fun nativePosition(h: Long): Long
    private external fun nativeDuration(h: Long): Long
    private external fun nativeCurrentToken(h: Long): Long
    private external fun nativeIsPlaying(h: Long): Boolean
    private external fun nativeTrackInfo(h: Long): String

    companion object {
        init { System.loadLibrary("pmengine") }

        /** Formatos com decodificador próprio pronto (fase 1). */
        val SUPPORTED = setOf("mp3", "flac", "wav")
        /** Formatos reconhecidos na biblioteca; decodificador chega na fase 2. */
        val KNOWN = setOf("mp3", "flac", "wav", "m4a", "opus", "ogg", "oga", "wma", "ape")
    }
}
