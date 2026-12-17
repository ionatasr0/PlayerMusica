package com.ionatas.playermusica.playback

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.graphics.Bitmap
import android.os.Build
import android.os.IBinder
import android.support.v4.media.MediaMetadataCompat
import android.support.v4.media.session.MediaSessionCompat
import android.support.v4.media.session.PlaybackStateCompat
import androidx.core.app.NotificationCompat
import androidx.core.app.ServiceCompat
import androidx.core.content.ContextCompat
import androidx.media.app.NotificationCompat.MediaStyle
import androidx.media.session.MediaButtonReceiver
import com.ionatas.playermusica.PlayerApp
import com.ionatas.playermusica.R
import com.ionatas.playermusica.ui.MainActivity
import kotlinx.coroutines.MainScope
import kotlinx.coroutines.cancel
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.launch

/**
 * Serviço em primeiro plano: mantém a música tocando com a tela apagada, publica a
 * sessão de mídia (tela de bloqueio, fones Bluetooth, relógio) e a notificação.
 */
class PlaybackService : Service() {

    private lateinit var session: MediaSessionCompat
    private val scope = MainScope()
    private val player get() = PlayerApp.instance.player
    private var artwork: Bitmap? = null
    private var artworkFor = -1L
    private var foreground = false
    private var lastSig = ""

    override fun onCreate() {
        super.onCreate()
        createChannel()
        session = MediaSessionCompat(this, "PlayerMusica").apply {
            setCallback(object : MediaSessionCompat.Callback() {
                override fun onPlay() = player.play()
                override fun onPause() = player.pause()
                override fun onSkipToNext() = player.next()
                override fun onSkipToPrevious() = player.previous()
                override fun onSeekTo(pos: Long) = player.seekTo(pos)
                override fun onStop() = player.pause()
            })
            setSessionActivity(contentIntent())
            isActive = true
        }
        player.onStateChanged = { update() }
        scope.launch { player.isPlaying.collectLatest { update() } }
        scope.launch { player.index.collectLatest { update() } }
        scope.launch { player.duration.collectLatest { update() } }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        MediaButtonReceiver.handleIntent(session, intent)
        update(forceForeground = true)
        return START_NOT_STICKY
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onTaskRemoved(rootIntent: Intent?) {
        if (!player.isPlaying.value) stopSelf()
    }

    override fun onDestroy() {
        player.onStateChanged = null
        scope.cancel()
        session.isActive = false
        session.release()
        super.onDestroy()
    }

    private fun update(forceForeground: Boolean = false) {
        val item = player.current
        if (item == null) {
            if (forceForeground) {   // startForegroundService exige startForeground antes de parar
                val n = NotificationCompat.Builder(this, CHANNEL).setSmallIcon(R.drawable.ic_notification).setSilent(true).build()
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q)
                    ServiceCompat.startForeground(this, NOTIF_ID, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK)
                else startForeground(NOTIF_ID, n)
                foreground = true
            }
            stopForegroundCompat(true)
            stopSelf()
            return
        }
        val t = item.track
        val playing = player.isPlaying.value
        if (artworkFor != t.id) {
            artworkFor = t.id
            artwork = PlayerApp.instance.artwork.cached(t, 512)
            scope.launch {
                val b = PlayerApp.instance.artwork.load(t, 512)
                if (artworkFor == t.id && b != null) { artwork = b; update() }
            }
        }
        session.setMetadata(
            MediaMetadataCompat.Builder()
                .putString(MediaMetadataCompat.METADATA_KEY_TITLE, t.title)
                .putString(MediaMetadataCompat.METADATA_KEY_ARTIST, t.artist)
                .putString(MediaMetadataCompat.METADATA_KEY_ALBUM, t.album)
                .putLong(MediaMetadataCompat.METADATA_KEY_DURATION, player.duration.value)
                .putBitmap(MediaMetadataCompat.METADATA_KEY_ALBUM_ART, artwork)
                .build()
        )
        session.setPlaybackState(
            PlaybackStateCompat.Builder()
                .setActions(
                    PlaybackStateCompat.ACTION_PLAY or PlaybackStateCompat.ACTION_PAUSE or PlaybackStateCompat.ACTION_PLAY_PAUSE or
                        PlaybackStateCompat.ACTION_SKIP_TO_NEXT or PlaybackStateCompat.ACTION_SKIP_TO_PREVIOUS or PlaybackStateCompat.ACTION_SEEK_TO
                )
                .setState(
                    if (playing) PlaybackStateCompat.STATE_PLAYING else PlaybackStateCompat.STATE_PAUSED,
                    player.position.value.now(), if (playing) 1f else 0f
                )
                .build()
        )
        // evita republicar a notificação quando nada visível mudou
        val sig = "${t.id}|$playing|${System.identityHashCode(artwork)}|$forceForeground"
        if (sig == lastSig && !forceForeground) return
        lastSig = sig
        val n = buildNotification(t.title, t.artist, playing)
        if (playing || forceForeground) {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q)
                ServiceCompat.startForeground(this, NOTIF_ID, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK)
            else startForeground(NOTIF_ID, n)
            foreground = true
            if (!playing) stopForegroundCompat(false)
        } else {
            // pausado: sai do primeiro plano mas mantém a notificação (pode ser dispensada)
            stopForegroundCompat(false)
            (getSystemService(NOTIFICATION_SERVICE) as NotificationManager).notify(NOTIF_ID, n)
        }
    }

    private fun stopForegroundCompat(remove: Boolean) {
        if (!foreground && !remove) return
        ServiceCompat.stopForeground(this, if (remove) ServiceCompat.STOP_FOREGROUND_REMOVE else ServiceCompat.STOP_FOREGROUND_DETACH)
        foreground = false
    }

    private fun buildNotification(title: String, artist: String, playing: Boolean): Notification {
        val prev = NotificationCompat.Action(android.R.drawable.ic_media_previous, "Anterior",
            MediaButtonReceiver.buildMediaButtonPendingIntent(this, PlaybackStateCompat.ACTION_SKIP_TO_PREVIOUS))
        val toggle = if (playing)
            NotificationCompat.Action(android.R.drawable.ic_media_pause, "Pausar",
                MediaButtonReceiver.buildMediaButtonPendingIntent(this, PlaybackStateCompat.ACTION_PAUSE))
        else
            NotificationCompat.Action(android.R.drawable.ic_media_play, "Tocar",
                MediaButtonReceiver.buildMediaButtonPendingIntent(this, PlaybackStateCompat.ACTION_PLAY))
        val next = NotificationCompat.Action(android.R.drawable.ic_media_next, "Próxima",
            MediaButtonReceiver.buildMediaButtonPendingIntent(this, PlaybackStateCompat.ACTION_SKIP_TO_NEXT))
        return NotificationCompat.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_notification)
            .setContentTitle(title)
            .setContentText(artist)
            .setLargeIcon(artwork)
            .setContentIntent(contentIntent())
            .setDeleteIntent(MediaButtonReceiver.buildMediaButtonPendingIntent(this, PlaybackStateCompat.ACTION_STOP))
            .setVisibility(NotificationCompat.VISIBILITY_PUBLIC)
            .setOnlyAlertOnce(true)
            .setSilent(true)
            .setOngoing(playing)
            .addAction(prev).addAction(toggle).addAction(next)
            .setStyle(MediaStyle().setMediaSession(session.sessionToken).setShowActionsInCompactView(0, 1, 2))
            .build()
    }

    private fun contentIntent(): PendingIntent = PendingIntent.getActivity(
        this, 0, Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP),
        PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
    )

    private fun createChannel() {
        val nm = getSystemService(NOTIFICATION_SERVICE) as NotificationManager
        if (nm.getNotificationChannel(CHANNEL) == null) {
            nm.createNotificationChannel(NotificationChannel(CHANNEL, "Reprodução", NotificationManager.IMPORTANCE_LOW).apply {
                description = "Controles da música tocando"
                setShowBadge(false)
                setSound(null, null)
            })
        }
    }

    companion object {
        private const val CHANNEL = "playback"
        private const val NOTIF_ID = 42

        fun start(context: Context) {
            runCatching { ContextCompat.startForegroundService(context, Intent(context, PlaybackService::class.java)) }
        }
    }
}
