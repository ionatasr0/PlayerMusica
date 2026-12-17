package com.ionatas.playermusica.ui.components

import android.graphics.Bitmap
import androidx.compose.animation.Crossfade
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.MoreVert
import androidx.compose.material.icons.rounded.MusicNote
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import com.ionatas.playermusica.PlayerApp
import com.ionatas.playermusica.data.Track
import com.ionatas.playermusica.ui.theme.LocalAccent
import com.ionatas.playermusica.ui.theme.Pm
import kotlin.math.abs

/** Capa com carregamento assíncrono, cache e transição suave; placeholder em degradê. */
@Composable
fun Artwork(track: Track?, modifier: Modifier = Modifier, size: Int = 256, shape: Shape = RoundedCornerShape(10.dp)) {
    val loader = PlayerApp.instance.artwork
    var bmp by remember(track?.id, size) { mutableStateOf<Bitmap?>(track?.let { loader.cached(it, size) }) }
    LaunchedEffect(track?.id, size) {
        if (track != null && bmp == null) bmp = loader.load(track, size)
    }
    Box(modifier.clip(shape)) {
        Crossfade(targetState = bmp, animationSpec = tween(250), label = "art") { b ->
            if (b != null) {
                Image(b.asImageBitmap(), null, Modifier.fillMaxSize(), contentScale = ContentScale.Crop)
            } else {
                Placeholder(track?.album ?: "")
            }
        }
    }
}

@Composable
private fun Placeholder(seed: String) {
    val palette = listOf(
        Color(0xFF6D5BFF) to Color(0xFF2A1F6B), Color(0xFFFF6B9A) to Color(0xFF5B1838),
        Color(0xFF37C9C9) to Color(0xFF0F3C49), Color(0xFFFFB648) to Color(0xFF5A3A10),
        Color(0xFF6FE27A) to Color(0xFF1C4A25), Color(0xFF59A6FF) to Color(0xFF122E57),
    )
    val (a, b) = palette[abs(seed.hashCode()) % palette.size]
    Box(
        Modifier.fillMaxSize().background(Brush.linearGradient(listOf(a.copy(alpha = 0.85f), b))),
        contentAlignment = Alignment.Center,
    ) {
        Icon(Icons.Rounded.MusicNote, null, tint = Color.White.copy(alpha = 0.75f), modifier = Modifier.fillMaxSize(0.38f))
    }
}

fun formatTime(ms: Long): String {
    val s = (ms.coerceAtLeast(0) / 1000)
    val h = s / 3600
    val m = (s % 3600) / 60
    val sec = s % 60
    return if (h > 0) "%d:%02d:%02d".format(h, m, sec) else "%d:%02d".format(m, sec)
}

data class MenuAction(val label: String, val action: () -> Unit)

@Composable
fun TrackRow(
    track: Track,
    isCurrent: Boolean,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    menu: List<MenuAction> = emptyList(),
    leading: (@Composable () -> Unit)? = null,
    trailing: (@Composable () -> Unit)? = null,
) {
    val accent = LocalAccent.current
    var menuOpen by remember { mutableStateOf(false) }
    Row(
        modifier
            .fillMaxWidth()
            .combinedClickable(onClick = onClick, onLongClick = { if (menu.isNotEmpty()) menuOpen = true })
            .padding(horizontal = 16.dp, vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        if (leading != null) leading() else Artwork(track, Modifier.size(48.dp), size = 128, shape = RoundedCornerShape(8.dp))
        Spacer(Modifier.width(14.dp))
        Column(Modifier.weight(1f)) {
            Text(
                track.title, maxLines = 1, overflow = TextOverflow.Ellipsis,
                color = if (isCurrent) accent else Pm.Text,
                style = MaterialTheme.typography.bodyLarge,
                fontWeight = if (isCurrent) FontWeight.SemiBold else FontWeight.Normal,
            )
            Row(verticalAlignment = Alignment.CenterVertically) {
                if (!track.supported) {
                    FormatChip("${track.formatLabel} • sem suporte")
                    Spacer(Modifier.width(6.dp))
                }
                Text(
                    "${track.artist} • ${formatTime(track.durationMs)}", maxLines = 1, overflow = TextOverflow.Ellipsis,
                    color = Pm.TextDim, style = MaterialTheme.typography.bodySmall,
                )
            }
        }
        if (trailing != null) trailing()
        if (menu.isNotEmpty()) {
            Box {
                IconButton(onClick = { menuOpen = true }) { Icon(Icons.Rounded.MoreVert, "Mais", tint = Pm.TextDim) }
                DropdownMenu(expanded = menuOpen, onDismissRequest = { menuOpen = false }) {
                    menu.forEach { m -> DropdownMenuItem(text = { Text(m.label) }, onClick = { menuOpen = false; m.action() }) }
                }
            }
        }
    }
}

@Composable
fun FormatChip(text: String) {
    Text(
        text, style = MaterialTheme.typography.labelSmall, color = Pm.TextDim,
        modifier = Modifier.clip(RoundedCornerShape(4.dp)).background(Pm.SurfaceHighest).padding(horizontal = 5.dp, vertical = 1.dp),
    )
}

@Composable
fun SectionSpacer(h: Dp = 8.dp) = Spacer(Modifier.size(h))
