package com.ionatas.playermusica.playback

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.os.Build
import android.os.SystemClock
import androidx.core.content.ContextCompat
import com.ionatas.playermusica.data.LibraryRepository
import com.ionatas.playermusica.data.Lyrics
import com.ionatas.playermusica.data.SortMode
import com.ionatas.playermusica.data.TagReader
import com.ionatas.playermusica.data.Track
import com.ionatas.playermusica.engine.NativeEngine
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.MainScope
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

data class QueueItem(val uid: Long, val track: Track)

enum class RepeatMode { OFF, ALL, ONE }

/** Posição + instante da leitura: a UI interpola entre leituras para animar suave. */
data class PositionSnapshot(val positionMs: Long, val atUptime: Long, val playing: Boolean) {
    fun now(): Long = if (playing) positionMs + (SystemClock.uptimeMillis() - atUptime) else positionMs
}

/**
 * Controla a reprodução: fila, repetição, aleatório, gapless (pré-carrega a próxima
 * faixa no motor), foco de áudio e fone desconectado. Fonte única de verdade da UI.
 */
class PlayerController(private val app: Context, private val repo: LibraryRepository) : NativeEngine.Listener {

    private val audioManager = app.getSystemService(Context.AUDIO_SERVICE) as AudioManager
    private val engine: NativeEngine = NativeEngine(
        Build.VERSION.SDK_INT,
        audioManager.getProperty(AudioManager.PROPERTY_OUTPUT_SAMPLE_RATE)?.toIntOrNull() ?: 48000,
        audioManager.getProperty(AudioManager.PROPERTY_OUTPUT_FRAMES_PER_BUFFER)?.toIntOrNull() ?: 256,
    ).also { it.listener = this }
    private val scope: CoroutineScope = MainScope()

    private val _queue = MutableStateFlow<List<QueueItem>>(emptyList())
    val queue: StateFlow<List<QueueItem>> = _queue
    private val _index = MutableStateFlow(-1)
    val index: StateFlow<Int> = _index
    private val _playing = MutableStateFlow(false)
    val isPlaying: StateFlow<Boolean> = _playing
    private val _position = MutableStateFlow(PositionSnapshot(0, 0, false))
    val position: StateFlow<PositionSnapshot> = _position
    private val _duration = MutableStateFlow(0L)
    val duration: StateFlow<Long> = _duration
    private val _shuffle = MutableStateFlow(false)
    val shuffle: StateFlow<Boolean> = _shuffle
    private val _repeat = MutableStateFlow(RepeatMode.OFF)
    val repeat: StateFlow<RepeatMode> = _repeat
    private val _info = MutableStateFlow("")
    val trackInfo: StateFlow<String> = _info
    private val _lyrics = MutableStateFlow<Lyrics?>(null)
    val lyrics: StateFlow<Lyrics?> = _lyrics
    private val _messages = MutableSharedFlow<String>(extraBufferCapacity = 8)
    val messages: SharedFlow<String> = _messages

    val current: QueueItem? get() = _queue.value.getOrNull(_index.value)

    private var uidCounter = 1L
    private var tokenCounter = 1L
    private val tokenToUid = HashMap<Long, Long>()
    private var loadedUid = -1L          // item carregado no motor
    private var nextPreparedUid = -1L
    private var restoredPositionMs = 0L
    private val failedUids = HashSet<Long>()
    private var originalOrder: List<QueueItem>? = null
    private var lyricsJob: Job? = null
    private var consecutiveErrors = 0

    /** Avisado quando algo muda que a notificação/sessão de mídia precisa refletir. */
    var onStateChanged: (() -> Unit)? = null

    init {
        startPositionPolling()
    }

    // ================================================================== comandos
    fun playTracks(tracks: List<Track>, startIndex: Int, shuffled: Boolean = false) {
        if (tracks.isEmpty()) return
        var items = tracks.map { QueueItem(uidCounter++, it) }
        val start = startIndex.coerceIn(0, items.lastIndex)
        failedUids.clear()
        if (shuffled) {
            originalOrder = items
            val first = if (startIndex >= 0) items[start] else items.random()
            items = listOf(first) + (items - first).shuffled()
            _queue.value = items
            _shuffle.value = true
            startItem(0, play = true)
        } else {
            originalOrder = null
            _shuffle.value = false
            _queue.value = items
            startItem(start, play = true)
        }
    }

    fun playAt(i: Int) {
        if (i in _queue.value.indices) startItem(i, play = true)
    }

    fun togglePlay() = if (_playing.value) pause() else play()

    fun play() {
        val item = current ?: return
        if (!requestFocus()) return
        if (loadedUid != item.uid) {
            startItem(_index.value, play = true, startMs = restoredPositionMs)
            restoredPositionMs = 0
            return
        }
        engine.play()
        setPlaying(true)
    }

    fun pause() {
        engine.pause()
        setPlaying(false)
        saveState()
    }

    fun next() {
        val n = nextIndex(_index.value, userSkip = true)
        if (n < 0) { _messages.tryEmit("Fim da fila"); return }
        startItem(n, play = _playing.value || loadedUid == -1L)
    }

    fun previous() {
        if (_position.value.now() > 3000) { seekTo(0); return }
        val p = prevIndex(_index.value)
        if (p < 0) { seekTo(0); return }
        startItem(p, play = _playing.value)
    }

    fun seekTo(ms: Long) {
        if (current == null) return
        if (loadedUid != current?.uid) { restoredPositionMs = ms; publishPosition(ms); return }
        engine.seekTo(ms)
        publishPosition(ms)
    }

    fun toggleShuffle() {
        val q = _queue.value
        val cur = current
        if (!_shuffle.value) {
            originalOrder = q
            val rest = q.filter { it.uid != cur?.uid }.shuffled()
            _queue.value = if (cur != null) listOf(cur) + rest else rest
            _index.value = if (cur != null) 0 else -1
            _shuffle.value = true
        } else {
            val orig = originalOrder
            if (orig != null) {
                val alive = q.map { it.uid }.toSet()
                val restored = orig.filter { it.uid in alive }
                val added = q.filter { item -> orig.none { it.uid == item.uid } }
                _queue.value = restored + added
                _index.value = _queue.value.indexOfFirst { it.uid == cur?.uid }
            }
            originalOrder = null
            _shuffle.value = false
        }
        afterQueueChange()
    }

    fun cycleRepeat() {
        _repeat.value = when (_repeat.value) { RepeatMode.OFF -> RepeatMode.ALL; RepeatMode.ALL -> RepeatMode.ONE; RepeatMode.ONE -> RepeatMode.OFF }
        afterQueueChange()
    }

    // ------------------------------------------------------------------ fila
    fun removeAt(i: Int) {
        val q = _queue.value.toMutableList()
        if (i !in q.indices) return
        val removed = q.removeAt(i)
        originalOrder = originalOrder?.filter { it.uid != removed.uid }
        val idx = _index.value
        when {
            q.isEmpty() -> { _queue.value = q; stopAll(); return }
            i < idx -> { _queue.value = q; _index.value = idx - 1 }
            i == idx -> {
                _queue.value = q
                val wasPlaying = _playing.value
                startItem(i.coerceAtMost(q.lastIndex), play = wasPlaying)
                return
            }
            else -> _queue.value = q
        }
        afterQueueChange()
    }

    fun move(from: Int, to: Int) {
        val q = _queue.value.toMutableList()
        if (from !in q.indices || to !in q.indices || from == to) return
        val cur = current
        q.add(to, q.removeAt(from))
        _queue.value = q
        _index.value = q.indexOfFirst { it.uid == cur?.uid }
        afterQueueChange()
    }

    fun addNext(track: Track) {
        val q = _queue.value.toMutableList()
        val item = QueueItem(uidCounter++, track)
        if (q.isEmpty()) { playTracks(listOf(track), 0); return }
        q.add(_index.value + 1, item)
        originalOrder = originalOrder?.plus(item)
        _queue.value = q
        _messages.tryEmit("Vai tocar a seguir: ${track.title}")
        afterQueueChange()
    }

    fun addToQueue(tracks: List<Track>) {
        if (_queue.value.isEmpty()) { playTracks(tracks, 0); return }
        val items = tracks.map { QueueItem(uidCounter++, it) }
        _queue.value = _queue.value + items
        originalOrder = originalOrder?.plus(items)
        _messages.tryEmit(if (tracks.size == 1) "Adicionada à fila" else "${tracks.size} faixas adicionadas à fila")
        afterQueueChange()
    }

    /** Limpa a fila mantendo só a faixa atual. */
    fun clearUpcoming() {
        val cur = current ?: return
        _queue.value = listOf(cur)
        _index.value = 0
        originalOrder = null
        _shuffle.value = false
        afterQueueChange()
    }

    /** Ordena as próximas faixas (as anteriores e a atual ficam onde estão). */
    fun sortUpcoming(mode: SortMode, descending: Boolean = false) {
        val q = _queue.value
        val idx = _index.value
        if (idx < 0) return
        val head = q.subList(0, idx + 1)
        val tail = q.subList(idx + 1, q.size)
        val sortedTracks = repo.sorted(tail.map { it.track }, mode, descending)
        val pool = tail.toMutableList()
        val sortedItems = sortedTracks.map { t -> pool.first { it.track === t }.also { pool.remove(it) } }
        _queue.value = head + sortedItems
        afterQueueChange()
    }

    private fun afterQueueChange() {
        prepareNext(force = true)
        saveState()
        onStateChanged?.invoke()
    }

    private fun stopAll() {
        engine.stop()
        loadedUid = -1
        _index.value = -1
        setPlaying(false)
        _duration.value = 0
        _lyrics.value = null
        publishPosition(0)
        saveState()
        onStateChanged?.invoke()
    }

    // ================================================================== motor
    private fun openFd(track: Track): Int = try {
        app.contentResolver.openFileDescriptor(track.uri, "r")?.detachFd() ?: -1
    } catch (e: Exception) { -1 }

    private fun newToken(uid: Long): Long {
        val t = tokenCounter++
        tokenToUid[t] = uid
        if (tokenToUid.size > 512) tokenToUid.keys.sorted().take(256).forEach { tokenToUid.remove(it) }
        return t
    }

    private fun startItem(i: Int, play: Boolean, startMs: Long = 0) {
        val q = _queue.value
        if (i !in q.indices) return
        var target = i
        if (!q[target].track.supported || q[target].uid in failedUids) {
            val t = q[target].track
            if (!t.supported) _messages.tryEmit("${t.formatLabel}: decodificador próprio chega na fase 2")
            target = nextIndex(i, userSkip = true)
            if (target < 0 || target == i) { _index.value = i; setPlaying(false); return }
        }
        val item = q[target]
        _index.value = target
        val fd = openFd(item.track)
        if (fd < 0) {
            onError(newToken(item.uid), "arquivo inacessível")
            return
        }
        if (play && !requestFocus()) return
        engine.load(fd, newToken(item.uid), startMs, play)
        loadedUid = item.uid
        nextPreparedUid = -1
        _duration.value = item.track.durationMs
        publishPosition(startMs)
        setPlaying(play)
        loadLyrics(item.track)
        prepareNext(force = true)
        saveState()
        onStateChanged?.invoke()
    }

    /** Pré-carrega a próxima faixa no motor (transição sem silêncio). */
    private fun prepareNext(force: Boolean = false) {
        if (loadedUid == -1L) return
        val n = nextIndex(_index.value, userSkip = false)
        if (n < 0) {
            if (nextPreparedUid != -1L) engine.clearNext()
            nextPreparedUid = -1
            return
        }
        val item = _queue.value[n]
        if (!force && item.uid == nextPreparedUid) return
        val fd = openFd(item.track)
        if (fd < 0) { engine.clearNext(); nextPreparedUid = -1; return }
        engine.setNext(fd, newToken(item.uid))
        nextPreparedUid = item.uid
    }

    private fun nextIndex(from: Int, userSkip: Boolean): Int {
        val q = _queue.value
        if (q.isEmpty()) return -1
        if (!userSkip && _repeat.value == RepeatMode.ONE && from in q.indices) return from
        var i = from
        repeat(q.size) {
            i++
            if (i >= q.size) {
                if (_repeat.value == RepeatMode.OFF) return -1
                i = 0
            }
            if (q[i].track.supported && q[i].uid !in failedUids) return i
        }
        return -1
    }

    private fun prevIndex(from: Int): Int {
        val q = _queue.value
        var i = from
        repeat(q.size) {
            i--
            if (i < 0) { if (_repeat.value == RepeatMode.OFF) return -1; i = q.lastIndex }
            if (q[i].track.supported && q[i].uid !in failedUids) return i
        }
        return -1
    }

    override fun onTrackStarted(token: Long) {
        val uid = tokenToUid[token] ?: return
        consecutiveErrors = 0
        val idx = _queue.value.indexOfFirst { it.uid == uid }
        if (idx < 0) return
        val changed = loadedUid != uid || _index.value != idx
        loadedUid = uid
        _index.value = idx
        if (nextPreparedUid == uid) nextPreparedUid = -1
        _duration.value = _queue.value[idx].track.durationMs
        if (changed) loadLyrics(_queue.value[idx].track)
        // após uma transição gapless a "próxima" mudou; num load ela já foi preparada
        prepareNext(force = false)
        saveState()
        onStateChanged?.invoke()
    }

    override fun onCompleted(token: Long) {
        // fim da fila (sem próxima)
        setPlaying(false)
        val first = nextIndex(-1, userSkip = true).takeIf { it >= 0 } ?: 0
        if (_queue.value.isNotEmpty()) {
            val item = _queue.value[first]
            _index.value = first
            val fd = openFd(item.track)
            if (fd >= 0) {
                engine.load(fd, newToken(item.uid), 0, false)
                loadedUid = item.uid
                loadLyrics(item.track)
                prepareNext(force = true)
            }
            publishPosition(0)
        }
        abandonFocus()
        saveState()
        onStateChanged?.invoke()
    }

    override fun onError(token: Long, message: String) {
        val uid = tokenToUid[token] ?: return
        val item = _queue.value.firstOrNull { it.uid == uid } ?: return
        failedUids += uid
        if (uid == nextPreparedUid) {        // a próxima falhou: escolhe outra
            nextPreparedUid = -1
            prepareNext(force = true)
            return
        }
        _messages.tryEmit("Não deu pra tocar \"${item.track.title}\": $message")
        consecutiveErrors++
        if (consecutiveErrors > _queue.value.size) { setPlaying(false); return }
        val idx = _queue.value.indexOfFirst { it.uid == uid }
        val n = nextIndex(idx, userSkip = true)
        if (n >= 0 && n != idx) startItem(n, play = _playing.value) else { loadedUid = -1; setPlaying(false) }
    }

    private fun setPlaying(p: Boolean) {
        if (_playing.value == p) return
        _playing.value = p
        if (p) {
            registerNoisy()
            PlaybackService.start(app)
        } else {
            unregisterNoisy()
        }
        publishPosition(_position.value.now())
        onStateChanged?.invoke()
    }

    private fun publishPosition(ms: Long) {
        _position.value = PositionSnapshot(ms, SystemClock.uptimeMillis(), _playing.value)
    }

    private fun startPositionPolling() = scope.launch {
        var tick = 0
        while (isActive) {
            if (loadedUid != -1L && loadedUid == current?.uid) {
                val pos = engine.positionMs
                val dur = engine.durationMs
                _position.value = PositionSnapshot(pos, SystemClock.uptimeMillis(), _playing.value)
                if (dur > 0) _duration.value = dur
                if (tick % 5 == 0) _info.value = engine.trackInfo
                if (_playing.value && tick % 50 == 0) saveState()
            }
            tick++
            delay(if (_playing.value) 200 else 600)
        }
    }

    // ================================================================== letras
    private fun loadLyrics(track: Track) {
        lyricsJob?.cancel()
        _lyrics.value = null
        lyricsJob = scope.launch {
            val l = withContext(Dispatchers.IO) {
                TagReader.readSidecarLrc(track)?.let { Lyrics.parse(it) }?.takeIf { it.synced }
                    ?: run {
                        val tags = TagReader.read(app, track, wantPicture = false)
                        tags.synced?.let { Lyrics(it, synced = true) }
                            ?: tags.lyrics?.let { Lyrics.parse(it) }
                    }
            }
            if (current?.track?.id == track.id) _lyrics.value = l
        }
    }

    // ================================================================== foco de áudio
    private var focusRequest: AudioFocusRequest? = null
    private var hasFocus = false
    private var resumeOnGain = false

    private val focusListener = AudioManager.OnAudioFocusChangeListener { change ->
        when (change) {
            AudioManager.AUDIOFOCUS_GAIN -> {
                engine.setVolume(1f)
                if (resumeOnGain) { resumeOnGain = false; play() }
            }
            AudioManager.AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK -> engine.setVolume(0.25f)
            AudioManager.AUDIOFOCUS_LOSS_TRANSIENT -> {
                if (_playing.value) { resumeOnGain = true; pause() }
            }
            AudioManager.AUDIOFOCUS_LOSS -> {
                hasFocus = false
                resumeOnGain = false
                pause()
            }
        }
    }

    private fun requestFocus(): Boolean {
        if (hasFocus) return true
        val req = focusRequest ?: AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
            .setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
            .setOnAudioFocusChangeListener(focusListener)
            .setWillPauseWhenDucked(false)
            .build().also { focusRequest = it }
        hasFocus = audioManager.requestAudioFocus(req) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED
        if (!hasFocus) _messages.tryEmit("Outro app está usando o áudio")
        return hasFocus
    }

    private fun abandonFocus() {
        focusRequest?.let { audioManager.abandonAudioFocusRequest(it) }
        hasFocus = false
    }

    // ================================================================== fone desconectado
    private var noisyRegistered = false
    private val noisyReceiver = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) {
            if (i.action == AudioManager.ACTION_AUDIO_BECOMING_NOISY) pause()
        }
    }

    private fun registerNoisy() {
        if (noisyRegistered) return
        ContextCompat.registerReceiver(app, noisyReceiver, IntentFilter(AudioManager.ACTION_AUDIO_BECOMING_NOISY), ContextCompat.RECEIVER_NOT_EXPORTED)
        noisyRegistered = true
    }

    private fun unregisterNoisy() {
        if (!noisyRegistered) return
        runCatching { app.unregisterReceiver(noisyReceiver) }
        noisyRegistered = false
    }

    // ================================================================== persistência
    private val prefs = app.getSharedPreferences("player", Context.MODE_PRIVATE)

    private fun saveState() {
        val q = _queue.value
        prefs.edit()
            .putString("queue", q.joinToString(",") { it.track.id.toString() })
            .putInt("index", _index.value)
            .putLong("position", _position.value.now())
            .putBoolean("shuffle", _shuffle.value)
            .putString("repeat", _repeat.value.name)
            .apply()
    }

    /** Restaura a fila da última sessão (sem tocar) depois que a biblioteca carregou. */
    fun restore() {
        if (_queue.value.isNotEmpty()) return
        val ids = prefs.getString("queue", "").orEmpty().split(',').mapNotNull { it.toLongOrNull() }
        if (ids.isEmpty()) return
        val tracks = ids.mapNotNull { repo.findById(it) }
        if (tracks.isEmpty()) return
        _queue.value = tracks.map { QueueItem(uidCounter++, it) }
        _index.value = prefs.getInt("index", 0).coerceIn(0, tracks.lastIndex)
        _shuffle.value = prefs.getBoolean("shuffle", false)
        _repeat.value = runCatching { RepeatMode.valueOf(prefs.getString("repeat", "OFF")!!) }.getOrDefault(RepeatMode.OFF)
        restoredPositionMs = prefs.getLong("position", 0)
        _duration.value = current?.track?.durationMs ?: 0
        publishPosition(restoredPositionMs)
        current?.let { loadLyrics(it.track) }
        onStateChanged?.invoke()
    }

    fun release() {
        engine.release()
        abandonFocus()
        unregisterNoisy()
    }
}
