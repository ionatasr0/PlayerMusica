package com.ionatas.playermusica.ui.screens

import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.spring
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Delete
import androidx.compose.material.icons.rounded.DragHandle
import androidx.compose.material.icons.rounded.Lyrics
import androidx.compose.material.icons.rounded.MoreVert
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.SwipeToDismissBox
import androidx.compose.material3.SwipeToDismissBoxValue
import androidx.compose.material3.Text
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.material3.rememberSwipeToDismissBoxState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.zIndex
import com.ionatas.playermusica.PlayerApp
import com.ionatas.playermusica.data.Lyrics
import com.ionatas.playermusica.data.SortMode
import com.ionatas.playermusica.ui.components.TrackRow
import com.ionatas.playermusica.ui.components.formatTime
import com.ionatas.playermusica.ui.theme.LocalAccent
import com.ionatas.playermusica.ui.theme.Pm
import kotlinx.coroutines.delay

// ===================================================================== LETRAS
@Composable
fun LyricsView(lyrics: Lyrics?, positionMs: Long, onSeek: (Long) -> Unit) {
    if (lyrics == null || lyrics.lines.isEmpty()) {
        Column(Modifier.fillMaxSize(), verticalArrangement = Arrangement.Center, horizontalAlignment = Alignment.CenterHorizontally) {
            Icon(Icons.Rounded.Lyrics, null, tint = Pm.TextFaint, modifier = Modifier.size(48.dp))
            Spacer(Modifier.height(12.dp))
            Text("Sem letra para esta faixa", style = MaterialTheme.typography.titleMedium)
            Spacer(Modifier.height(6.dp))
            Text(
                "Coloque um arquivo .lrc com o mesmo nome da música na mesma pasta, ou embuta a letra nas tags (USLT/SYLT ou LYRICS).",
                color = Pm.TextDim, textAlign = TextAlign.Center, style = MaterialTheme.typography.bodySmall,
                modifier = Modifier.padding(horizontal = 16.dp),
            )
        }
        return
    }
    if (!lyrics.synced) {
        Text(
            lyrics.lines.joinToString("\n") { it.text },
            style = MaterialTheme.typography.titleMedium.copy(lineHeight = 30.sp), color = Pm.Text,
            modifier = Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(vertical = 8.dp),
        )
        return
    }
    val active = lyrics.indexAt(positionMs)
    val listState = rememberLazyListState()
    val density = LocalDensity.current
    var userScrolledAt by remember { mutableLongStateOf(0L) }
    LaunchedEffect(listState.isScrollInProgress) {
        if (listState.isScrollInProgress) userScrolledAt = System.currentTimeMillis()
    }
    LaunchedEffect(active) {
        if (active < 0) return@LaunchedEffect
        if (System.currentTimeMillis() - userScrolledAt < 3500) return@LaunchedEffect   // respeita a rolagem manual
        val viewport = listState.layoutInfo.viewportSize.height
        listState.animateScrollToItem(active, -(viewport / 3))
    }
    LazyColumn(
        state = listState,
        modifier = Modifier.fillMaxSize(),
        contentPadding = PaddingValues(vertical = with(density) { 120.dp }),
    ) {
        itemsIndexed(lyrics.lines) { i, line ->
            val isActive = i == active
            val color by animateColorAsState(
                when { isActive -> Color.White; i < active -> Pm.TextDim.copy(alpha = 0.55f); else -> Pm.TextDim.copy(alpha = 0.75f) },
                label = "lc",
            )
            val scale by animateFloatAsState(if (isActive) 1.04f else 1f, spring(dampingRatio = 0.7f, stiffness = Spring.StiffnessLow), label = "ls")
            Text(
                line.text.ifBlank { "♪" },
                color = color,
                fontWeight = if (isActive) FontWeight.Bold else FontWeight.SemiBold,
                fontSize = 24.sp, lineHeight = 31.sp,
                modifier = Modifier
                    .fillMaxWidth()
                    .graphicsLayer { scaleX = scale; scaleY = scale; transformOrigin = androidx.compose.ui.graphics.TransformOrigin(0f, 0.5f) }
                    .clip(RoundedCornerShape(10.dp))
                    .clickable { onSeek(line.timeMs) }
                    .padding(vertical = 9.dp, horizontal = 4.dp),
            )
        }
    }
}

// ===================================================================== FILA
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun QueueSheet(onDismiss: () -> Unit) {
    val player = PlayerApp.instance.player
    val queue by player.queue.collectAsState()
    val index by player.index.collectAsState()
    val playing by player.isPlaying.collectAsState()
    val accent = LocalAccent.current
    val sheet = rememberModalBottomSheetState(skipPartiallyExpanded = true)
    val listState = rememberLazyListState()
    val latestQueue by rememberUpdatedState(queue)
    var draggingUid by remember { mutableStateOf<Long?>(null) }
    var dragDelta by remember { mutableFloatStateOf(0f) }
    var menu by remember { mutableStateOf(false) }

    LaunchedEffect(Unit) {
        delay(150)
        if (index > 0) listState.scrollToItem((index - 1).coerceAtLeast(0))
    }

    ModalBottomSheet(onDismissRequest = onDismiss, sheetState = sheet, containerColor = Pm.Surface, dragHandle = null) {
        Column(Modifier.fillMaxWidth().fillMaxSize(0.92f)) {
            Box(Modifier.align(Alignment.CenterHorizontally).padding(top = 10.dp).size(40.dp, 4.dp).clip(RoundedCornerShape(2.dp)).background(Pm.Outline))
            Row(Modifier.padding(start = 20.dp, end = 8.dp, top = 8.dp), verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text("Fila", style = MaterialTheme.typography.headlineSmall)
                    val remaining = queue.drop(index + 1).sumOf { it.track.durationMs }
                    Text("${queue.size} faixas • ${formatTime(remaining)} restantes", color = Pm.TextDim, style = MaterialTheme.typography.bodySmall)
                }
                Box {
                    IconButton(onClick = { menu = true }) { Icon(Icons.Rounded.MoreVert, "Opções da fila") }
                    DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                        DropdownMenuItem(text = { Text("Embaralhar") }, onClick = { menu = false; player.toggleShuffle() })
                        listOf(SortMode.TITLE, SortMode.ARTIST, SortMode.ALBUM, SortMode.DURATION).forEach { m ->
                            DropdownMenuItem(text = { Text("Ordenar próximas por ${m.label.lowercase()}") }, onClick = { menu = false; player.sortUpcoming(m) })
                        }
                        DropdownMenuItem(text = { Text("Limpar fila") }, onClick = { menu = false; player.clearUpcoming() })
                    }
                }
            }
            Text(
                "Arraste ≡ para reordenar • deslize para o lado para remover",
                color = Pm.TextFaint, style = MaterialTheme.typography.labelSmall, modifier = Modifier.padding(start = 20.dp, bottom = 6.dp),
            )
            HorizontalDivider(color = Pm.Outline)
            LazyColumn(state = listState, modifier = Modifier.fillMaxSize(), contentPadding = PaddingValues(bottom = 32.dp)) {
                itemsIndexed(queue, key = { _, q -> q.uid }) { i, q ->
                    val isDragging = draggingUid == q.uid
                    val elevation by animateFloatAsState(if (isDragging) 16f else 0f, label = "elev")
                    val dismiss = rememberSwipeToDismissBoxState(confirmValueChange = { v ->
                        if (v != SwipeToDismissBoxValue.Settled) {
                            val idx = latestQueue.indexOfFirst { it.uid == q.uid }
                            if (idx >= 0) player.removeAt(idx)
                            true
                        } else false
                    })
                    Box(
                        Modifier
                            .zIndex(if (isDragging) 1f else 0f)
                            .graphicsLayer { translationY = if (isDragging) dragDelta else 0f }
                            .then(if (isDragging) Modifier else Modifier.animateItem())
                            .shadow(elevation.dp)
                    ) {
                        SwipeToDismissBox(
                            state = dismiss,
                            backgroundContent = {
                                Row(
                                    Modifier.fillMaxSize().background(Pm.Danger.copy(alpha = 0.85f)).padding(horizontal = 24.dp),
                                    verticalAlignment = Alignment.CenterVertically,
                                    horizontalArrangement = if (dismiss.dismissDirection == SwipeToDismissBoxValue.StartToEnd) Arrangement.Start else Arrangement.End,
                                ) { Icon(Icons.Rounded.Delete, "Remover", tint = Color.White) }
                            },
                        ) {
                            Box(Modifier.background(if (i == index) accent.copy(alpha = 0.10f).compositeOver(Pm.Surface) else if (isDragging) Pm.SurfaceHigh else Pm.Surface)) {
                                TrackRow(
                                    q.track, isCurrent = i == index, onClick = { player.playAt(i) },
                                    trailing = {
                                        if (i == index) Equalizer(accent, playing, Modifier.padding(end = 8.dp))
                                        Icon(
                                            Icons.Rounded.DragHandle, "Arrastar para reordenar", tint = Pm.TextDim,
                                            modifier = Modifier
                                                .size(40.dp)
                                                .padding(8.dp)
                                                .pointerInput(q.uid) {
                                                    detectDragGestures(
                                                        onDragStart = { draggingUid = q.uid; dragDelta = 0f },
                                                        onDragEnd = { draggingUid = null; dragDelta = 0f },
                                                        onDragCancel = { draggingUid = null; dragDelta = 0f },
                                                        onDrag = { change, amount ->
                                                            change.consume()
                                                            dragDelta += amount.y
                                                            val list = latestQueue
                                                            val from = list.indexOfFirst { it.uid == q.uid }
                                                            val infos = listState.layoutInfo.visibleItemsInfo
                                                            val me = infos.firstOrNull { it.key == q.uid } ?: return@detectDragGestures
                                                            if (dragDelta > 0) {
                                                                val nx = infos.firstOrNull { it.index == me.index + 1 }
                                                                if (nx != null && dragDelta > nx.size / 2f && from + 1 < list.size) {
                                                                    player.move(from, from + 1); dragDelta -= nx.size
                                                                }
                                                            } else {
                                                                val pv = infos.firstOrNull { it.index == me.index - 1 }
                                                                if (pv != null && -dragDelta > pv.size / 2f && from > 0) {
                                                                    player.move(from, from - 1); dragDelta += pv.size
                                                                }
                                                            }
                                                        },
                                                    )
                                                },
                                        )
                                    },
                                )
                            }
                        }
                    }
                }
            }
        }
    }
}

private fun Color.compositeOver(bg: Color): Color {
    val a = alpha
    return Color(red * a + bg.red * (1 - a), green * a + bg.green * (1 - a), blue * a + bg.blue * (1 - a), 1f)
}
