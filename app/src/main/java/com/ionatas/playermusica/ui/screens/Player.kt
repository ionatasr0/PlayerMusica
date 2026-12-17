package com.ionatas.playermusica.ui.screens

import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.Crossfade
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.RepeatMode as AnimRepeatMode
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.scaleIn
import androidx.compose.animation.scaleOut
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.background
import androidx.compose.foundation.basicMarquee
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectHorizontalDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.detectVerticalDragGestures
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.QueueMusic
import androidx.compose.material.icons.rounded.KeyboardArrowDown
import androidx.compose.material.icons.rounded.Lyrics
import androidx.compose.material.icons.rounded.Pause
import androidx.compose.material.icons.rounded.PlayArrow
import androidx.compose.material.icons.rounded.Repeat
import androidx.compose.material.icons.rounded.RepeatOne
import androidx.compose.material.icons.rounded.Shuffle
import androidx.compose.material.icons.rounded.SkipNext
import androidx.compose.material.icons.rounded.SkipPrevious
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.State
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.runtime.withFrameMillis
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.lerp
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.ionatas.playermusica.PlayerApp
import com.ionatas.playermusica.playback.PositionSnapshot
import com.ionatas.playermusica.playback.RepeatMode
import com.ionatas.playermusica.ui.components.Artwork
import com.ionatas.playermusica.ui.components.formatTime
import com.ionatas.playermusica.ui.theme.LocalAccent
import com.ionatas.playermusica.ui.theme.Pm
import kotlinx.coroutines.launch
import kotlin.math.abs

private val expandSpring = spring<Float>(dampingRatio = 0.86f, stiffness = Spring.StiffnessMediumLow)

/** Posição interpolada a cada frame entre as leituras do motor → barra 100% fluida. */
@Composable
fun rememberPosition(snap: PositionSnapshot): State<Long> {
    val state = remember { mutableLongStateOf(snap.positionMs) }
    LaunchedEffect(snap) {
        if (!snap.playing) { state.longValue = snap.positionMs; return@LaunchedEffect }
        while (true) withFrameMillis { state.longValue = snap.now() }
    }
    return state
}

// ===================================================================== MINI PLAYER
@Composable
fun MiniPlayer(expand: Animatable<Float, *>, screenHeightPx: Float) {
    val player = PlayerApp.instance.player
    val queue by player.queue.collectAsState()
    val index by player.index.collectAsState()
    val playing by player.isPlaying.collectAsState()
    val snap by player.position.collectAsState()
    val duration by player.duration.collectAsState()
    val pos by rememberPosition(snap)
    val item = queue.getOrNull(index) ?: return
    val accent = LocalAccent.current
    val scope = rememberCoroutineScope()

    Box(
        Modifier
            .fillMaxWidth()
            .padding(horizontal = 8.dp, vertical = 6.dp)
            .shadow(12.dp, RoundedCornerShape(16.dp))
            .clip(RoundedCornerShape(16.dp))
            .background(Brush.horizontalGradient(listOf(lerp(Pm.SurfaceHigh, accent, 0.18f), Pm.SurfaceHigh)))
            .clickable { scope.launch { expand.animateTo(1f, expandSpring) } }
            .pointerInput(Unit) {
                detectVerticalDragGestures(
                    onVerticalDrag = { _, dy -> scope.launch { expand.snapTo((expand.value - dy / screenHeightPx).coerceIn(0f, 1f)) } },
                    onDragEnd = { scope.launch { expand.animateTo(if (expand.value > 0.15f) 1f else 0f, expandSpring) } },
                )
            }
    ) {
        Row(Modifier.padding(8.dp), verticalAlignment = Alignment.CenterVertically) {
            AnimatedContent(item.track, transitionSpec = { (fadeIn() + scaleIn(initialScale = 0.9f)) togetherWith fadeOut() }, label = "miniArt") { t ->
                Artwork(t, Modifier.size(46.dp), size = 128, shape = RoundedCornerShape(10.dp))
            }
            Spacer(Modifier.width(12.dp))
            Column(Modifier.weight(1f)) {
                Text(item.track.title, maxLines = 1, overflow = TextOverflow.Ellipsis, style = MaterialTheme.typography.bodyLarge, fontWeight = FontWeight.SemiBold)
                Text(item.track.artist, maxLines = 1, overflow = TextOverflow.Ellipsis, style = MaterialTheme.typography.bodySmall, color = Pm.TextDim)
            }
            PlayPauseIcon(playing, Modifier.size(44.dp)) { player.togglePlay() }
            IconButton(onClick = { player.next() }) { Icon(Icons.Rounded.SkipNext, "Próxima") }
        }
        // progresso fininho na base
        val frac = if (duration > 0) (pos.toFloat() / duration).coerceIn(0f, 1f) else 0f
        Box(Modifier.align(Alignment.BottomStart).fillMaxWidth().height(2.dp).background(Color.White.copy(alpha = 0.08f)))
        Box(Modifier.align(Alignment.BottomStart).fillMaxWidth(frac).height(2.dp).background(accent))
    }
}

@Composable
private fun PlayPauseIcon(playing: Boolean, modifier: Modifier = Modifier, onClick: () -> Unit) {
    IconButton(onClick = onClick, modifier = modifier) {
        Crossfade(playing, animationSpec = tween(160), label = "pp") { p ->
            Icon(if (p) Icons.Rounded.Pause else Icons.Rounded.PlayArrow, if (p) "Pausar" else "Tocar", Modifier.size(30.dp))
        }
    }
}

// ===================================================================== PLAYER COMPLETO
@Composable
fun NowPlayingScreen(expand: Animatable<Float, *>, screenHeightPx: Float) {
    val player = PlayerApp.instance.player
    val queue by player.queue.collectAsState()
    val index by player.index.collectAsState()
    val playing by player.isPlaying.collectAsState()
    val snap by player.position.collectAsState()
    val duration by player.duration.collectAsState()
    val shuffle by player.shuffle.collectAsState()
    val repeat by player.repeat.collectAsState()
    val info by player.trackInfo.collectAsState()
    val lyrics by player.lyrics.collectAsState()
    val item = queue.getOrNull(index) ?: return
    val accent = LocalAccent.current
    val scope = rememberCoroutineScope()
    val pos by rememberPosition(snap)
    var showLyrics by remember { mutableStateOf(false) }
    var showQueue by remember { mutableStateOf(false) }

    Box(
        Modifier
            .fillMaxSize()
            .graphicsLayer { translationY = (1f - expand.value) * screenHeightPx }
            .background(Pm.Bg)
            .background(Brush.verticalGradient(0f to lerp(Pm.Bg, accent, 0.38f), 0.55f to lerp(Pm.Bg, accent, 0.10f), 1f to Pm.Bg))
            .clickable(remember { MutableInteractionSource() }, null) {}   // não deixa o toque vazar para trás
            .pointerInput(Unit) {
                detectVerticalDragGestures(
                    onVerticalDrag = { _, dy -> scope.launch { expand.snapTo((expand.value - dy / screenHeightPx).coerceIn(0f, 1f)) } },
                    onDragEnd = { scope.launch { expand.animateTo(if (expand.value < 0.8f) 0f else 1f, expandSpring) } },
                )
            }
            .statusBarsPadding()
            .navigationBarsPadding()
    ) {
        Column(Modifier.fillMaxSize().padding(horizontal = 24.dp)) {
            // topo
            Row(Modifier.fillMaxWidth().padding(top = 4.dp), verticalAlignment = Alignment.CenterVertically) {
                IconButton(onClick = { scope.launch { expand.animateTo(0f, expandSpring) } }) {
                    Icon(Icons.Rounded.KeyboardArrowDown, "Minimizar", Modifier.size(30.dp))
                }
                Column(Modifier.weight(1f), horizontalAlignment = Alignment.CenterHorizontally) {
                    Text("TOCANDO DA FILA", style = MaterialTheme.typography.labelSmall, color = Pm.TextDim)
                    Text("${index + 1} de ${queue.size}", style = MaterialTheme.typography.bodySmall, fontWeight = FontWeight.SemiBold)
                }
                IconButton(onClick = { showQueue = true }) { Icon(Icons.AutoMirrored.Rounded.QueueMusic, "Fila") }
            }
            // capa ou letra
            Box(Modifier.fillMaxWidth().weight(1f).padding(vertical = 16.dp), contentAlignment = Alignment.Center) {
                Crossfade(showLyrics, animationSpec = tween(300), label = "lyr") { l ->
                    if (l) LyricsView(lyrics, pos, onSeek = { player.seekTo(it) })
                    else ArtworkPager(item.track, playing, onNext = { player.next() }, onPrev = { player.previous() })
                }
            }
            // título
            AnimatedContent(item.track, transitionSpec = { fadeIn(tween(250)) togetherWith fadeOut(tween(150)) }, label = "title") { t ->
                Column {
                    Text(t.title, style = MaterialTheme.typography.headlineSmall, fontWeight = FontWeight.Bold, maxLines = 1, modifier = Modifier.basicMarquee())
                    Text(t.artist, style = MaterialTheme.typography.titleMedium, color = Pm.TextDim, maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
            }
            Spacer(Modifier.height(18.dp))
            SeekBar(pos, duration, accent, onSeek = { player.seekTo(it) })
            Spacer(Modifier.height(8.dp))
            // controles
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                ToggleIcon(Icons.Rounded.Shuffle, "Aleatório", shuffle, accent) { player.toggleShuffle() }
                IconButton(onClick = { player.previous() }, Modifier.size(56.dp)) { Icon(Icons.Rounded.SkipPrevious, "Anterior", Modifier.size(38.dp)) }
                BigPlayButton(playing, accent) { player.togglePlay() }
                IconButton(onClick = { player.next() }, Modifier.size(56.dp)) { Icon(Icons.Rounded.SkipNext, "Próxima", Modifier.size(38.dp)) }
                ToggleIcon(if (repeat == RepeatMode.ONE) Icons.Rounded.RepeatOne else Icons.Rounded.Repeat, "Repetir", repeat != RepeatMode.OFF, accent) { player.cycleRepeat() }
            }
            Spacer(Modifier.height(12.dp))
            // rodapé
            Row(Modifier.fillMaxWidth().padding(bottom = 12.dp), verticalAlignment = Alignment.CenterVertically) {
                ToggleIcon(Icons.Rounded.Lyrics, "Letra", showLyrics, accent) { showLyrics = !showLyrics }
                Text(
                    info, style = MaterialTheme.typography.labelSmall, color = Pm.TextFaint, textAlign = TextAlign.Center,
                    maxLines = 1, overflow = TextOverflow.Ellipsis, modifier = Modifier.weight(1f).padding(horizontal = 8.dp),
                )
                IconButton(onClick = { showQueue = true }) { Icon(Icons.AutoMirrored.Rounded.QueueMusic, "Fila", tint = Pm.TextDim) }
            }
        }
    }
    if (showQueue) QueueSheet(onDismiss = { showQueue = false })
}

@Composable
private fun ArtworkPager(track: com.ionatas.playermusica.data.Track, playing: Boolean, onNext: () -> Unit, onPrev: () -> Unit) {
    val scale by animateFloatAsState(if (playing) 1f else 0.86f, spring(dampingRatio = 0.6f, stiffness = Spring.StiffnessLow), label = "artScale")
    var dragX by remember { mutableFloatStateOf(0f) }
    val animX by animateFloatAsState(dragX, spring(stiffness = Spring.StiffnessMedium), label = "dragX")
    val density = LocalDensity.current
    val threshold = with(density) { 90.dp.toPx() }
    Box(
        Modifier.fillMaxSize().pointerInput(Unit) {
            detectHorizontalDragGestures(
                onHorizontalDrag = { _, dx -> dragX += dx },
                onDragEnd = {
                    if (dragX < -threshold) onNext() else if (dragX > threshold) onPrev()
                    dragX = 0f
                },
                onDragCancel = { dragX = 0f },
            )
        },
        contentAlignment = Alignment.Center,
    ) {
        AnimatedContent(track, transitionSpec = { (fadeIn(tween(300)) + scaleIn(initialScale = 0.92f, animationSpec = tween(300))) togetherWith (fadeOut(tween(200)) + scaleOut(targetScale = 0.92f)) }, label = "art") { t ->
            Artwork(
                t,
                Modifier
                    .fillMaxWidth()
                    .aspectRatio(1f)
                    .graphicsLayer {
                        scaleX = scale; scaleY = scale
                        translationX = animX * 0.6f
                        rotationZ = animX / 60f
                        alpha = 1f - (abs(animX) / (threshold * 4)).coerceAtMost(0.5f)
                    }
                    .shadow(if (playing) 32.dp else 12.dp, RoundedCornerShape(22.dp)),
                size = 1024,
                shape = RoundedCornerShape(22.dp),
            )
        }
    }
}

@Composable
private fun ToggleIcon(icon: androidx.compose.ui.graphics.vector.ImageVector, desc: String, on: Boolean, accent: Color, onClick: () -> Unit) {
    val tint by animateColorAsState(if (on) accent else Pm.TextDim, label = "tint")
    IconButton(onClick = onClick) {
        Box(contentAlignment = Alignment.Center) {
            Icon(icon, desc, tint = tint)
            if (on) Box(Modifier.padding(top = 30.dp).size(4.dp).clip(CircleShape).background(accent))
        }
    }
}

@Composable
private fun BigPlayButton(playing: Boolean, accent: Color, onClick: () -> Unit) {
    val corner by animateFloatAsState(if (playing) 24f else 40f, spring(stiffness = Spring.StiffnessMediumLow), label = "corner")
    val press = remember { MutableInteractionSource() }
    Box(
        Modifier
            .size(76.dp)
            .shadow(18.dp, RoundedCornerShape(corner.dp), ambientColor = accent, spotColor = accent)
            .clip(RoundedCornerShape(corner.dp))
            .background(accent)
            .clickable(press, null, onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Crossfade(playing, animationSpec = tween(160), label = "bigpp") { p ->
            Icon(if (p) Icons.Rounded.Pause else Icons.Rounded.PlayArrow, if (p) "Pausar" else "Tocar", Modifier.size(42.dp), tint = Color(0xFF111111))
        }
    }
}

// ===================================================================== BARRA DE TEMPO
@Composable
fun SeekBar(positionMs: Long, durationMs: Long, accent: Color, onSeek: (Long) -> Unit) {
    var dragging by remember { mutableStateOf(false) }
    var dragFrac by remember { mutableFloatStateOf(0f) }
    var widthPx by remember { mutableFloatStateOf(1f) }
    val frac = if (dragging) dragFrac else if (durationMs > 0) (positionMs.toFloat() / durationMs).coerceIn(0f, 1f) else 0f
    val thick by animateFloatAsState(if (dragging) 10f else 5f, label = "thick")
    val thumb by animateFloatAsState(if (dragging) 9f else 6f, label = "thumb")
    Column {
        Box(
            Modifier
                .fillMaxWidth()
                .height(28.dp)
                .pointerInput(durationMs) {
                    widthPx = size.width.toFloat()
                    detectTapGestures { o -> onSeek((o.x / size.width * durationMs).toLong()) }
                }
                .pointerInput(durationMs) {
                    detectHorizontalDragGestures(
                        onDragStart = { o -> dragging = true; dragFrac = (o.x / size.width).coerceIn(0f, 1f) },
                        onHorizontalDrag = { ch, _ -> dragFrac = (ch.position.x / size.width).coerceIn(0f, 1f) },
                        onDragEnd = { onSeek((dragFrac * durationMs).toLong()); dragging = false },
                        onDragCancel = { dragging = false },
                    )
                }
                .drawBehind {
                    val h = thick.dp.toPx()
                    val y = size.height / 2
                    drawRoundRect(Color.White.copy(alpha = 0.14f), Offset(0f, y - h / 2), Size(size.width, h), CornerRadius(h / 2))
                    drawRoundRect(accent, Offset(0f, y - h / 2), Size(size.width * frac, h), CornerRadius(h / 2))
                    drawCircle(Color.White, thumb.dp.toPx(), Offset(size.width * frac, y))
                },
        )
        Row(Modifier.fillMaxWidth()) {
            Text(formatTime(if (dragging) (dragFrac * durationMs).toLong() else positionMs), style = MaterialTheme.typography.labelSmall, color = Pm.TextDim)
            Spacer(Modifier.weight(1f))
            Text("-" + formatTime(durationMs - (if (dragging) (dragFrac * durationMs).toLong() else positionMs)), style = MaterialTheme.typography.labelSmall, color = Pm.TextDim)
        }
    }
}

/** Barrinhas animadas de "tocando agora". */
@Composable
fun Equalizer(color: Color, playing: Boolean, modifier: Modifier = Modifier) {
    val t = rememberInfiniteTransition(label = "eq")
    val bars = (0 until 3).map { i ->
        t.animateFloat(0.25f, 1f, infiniteRepeatable(tween(420 + i * 130, easing = FastOutSlowInEasing), AnimRepeatMode.Reverse), label = "b$i")
    }
    Row(modifier.size(18.dp), horizontalArrangement = Arrangement.spacedBy(2.dp), verticalAlignment = Alignment.Bottom) {
        bars.forEach { b ->
            Box(Modifier.weight(1f).fillMaxHeight(if (playing) b.value else 0.3f).clip(RoundedCornerShape(1.dp)).background(color))
        }
    }
}
