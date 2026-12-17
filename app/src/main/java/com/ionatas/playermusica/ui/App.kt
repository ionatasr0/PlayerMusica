package com.ionatas.playermusica.ui

import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.scaleIn
import androidx.compose.animation.slideInHorizontally
import androidx.compose.animation.slideOutHorizontally
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Album
import androidx.compose.material.icons.rounded.LibraryMusic
import androidx.compose.material.icons.rounded.Person
import androidx.compose.material3.Button
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.NavigationBarItemDefaults
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import com.ionatas.playermusica.PlayerApp
import com.ionatas.playermusica.data.Album
import com.ionatas.playermusica.data.Artist
import com.ionatas.playermusica.ui.screens.AlbumDetailScreen
import com.ionatas.playermusica.ui.screens.AlbumsTab
import com.ionatas.playermusica.ui.screens.ArtistDetailScreen
import com.ionatas.playermusica.ui.screens.ArtistsTab
import com.ionatas.playermusica.ui.screens.MiniPlayer
import com.ionatas.playermusica.ui.screens.NowPlayingScreen
import com.ionatas.playermusica.ui.screens.TracksTab
import com.ionatas.playermusica.ui.theme.LocalAccent
import com.ionatas.playermusica.ui.theme.Pm
import kotlinx.coroutines.launch

sealed interface Detail {
    data class AlbumD(val album: Album) : Detail
    data class ArtistD(val artist: Artist) : Detail
}

private data class Tab(val label: String, val icon: androidx.compose.ui.graphics.vector.ImageVector)
private val tabs = listOf(Tab("Faixas", Icons.Rounded.LibraryMusic), Tab("Artistas", Icons.Rounded.Person), Tab("Álbuns", Icons.Rounded.Album))

@Composable
fun AppRoot(hasPermission: Boolean, onRequestPermission: () -> Unit) {
    val app = PlayerApp.instance
    val player = app.player
    val library by app.library.library.collectAsState()
    val queue by player.queue.collectAsState()
    val index by player.index.collectAsState()
    val current = queue.getOrNull(index)
    val scope = rememberCoroutineScope()
    val snackbar = remember { SnackbarHostState() }

    var tab by rememberSaveable { mutableStateOf(0) }
    var detail by remember { mutableStateOf<Detail?>(null) }
    val expand = remember { Animatable(0f) }    // 0 = mini player, 1 = player em tela cheia

    // cor de destaque vinda da capa
    var accentTarget by remember { mutableStateOf(Pm.Accent) }
    LaunchedEffect(current?.track?.id) {
        val t = current?.track ?: return@LaunchedEffect
        accentTarget = app.artwork.accent(t)?.let { boost(Color(it)) } ?: Pm.Accent
    }
    val accent by animateColorAsState(accentTarget, tween(600), label = "accent")

    LaunchedEffect(Unit) { player.messages.collect { snackbar.showSnackbar(it) } }

    BackHandler(enabled = expand.targetValue > 0.5f || detail != null) {
        if (expand.targetValue > 0.5f) scope.launch { expand.animateTo(0f, spring(dampingRatio = 0.85f, stiffness = Spring.StiffnessMediumLow)) }
        else detail = null
    }

    CompositionLocalProvider(LocalAccent provides accent) {
        BoxWithConstraints(Modifier.fillMaxSize().background(Pm.Bg)) {
            val heightPx = with(LocalDensity.current) { maxHeight.toPx() }
            Column(Modifier.fillMaxSize()) {
                Box(Modifier.weight(1f)) {
                    if (!hasPermission) {
                        PermissionPrompt(onRequestPermission)
                    } else {
                        AnimatedContent(
                            targetState = detail ?: tab,
                            transitionSpec = {
                                if (targetState is Detail) (slideInHorizontally { it / 3 } + fadeIn()) togetherWith (slideOutHorizontally { -it / 6 } + fadeOut())
                                else if (initialState is Detail) (slideInHorizontally { -it / 6 } + fadeIn()) togetherWith (slideOutHorizontally { it / 3 } + fadeOut())
                                else (fadeIn(tween(220)) + scaleIn(initialScale = 0.98f)) togetherWith fadeOut(tween(120))
                            },
                            label = "content",
                        ) { state ->
                            when (state) {
                                is Detail.AlbumD -> AlbumDetailScreen(state.album, onBack = { detail = null })
                                is Detail.ArtistD -> ArtistDetailScreen(state.artist, onBack = { detail = null }, onAlbum = { detail = Detail.AlbumD(it) })
                                0 -> TracksTab(library)
                                1 -> ArtistsTab(library, onArtist = { detail = Detail.ArtistD(it) })
                                else -> AlbumsTab(library, onAlbum = { detail = Detail.AlbumD(it) })
                            }
                        }
                    }
                }
                // mini player + hotbar
                Column(Modifier.graphicsLayer { alpha = 1f - expand.value; translationY = expand.value * 80f }) {
                    if (current != null) MiniPlayer(expand, heightPx)
                    NavigationBar(containerColor = Pm.Surface, tonalElevation = 0.dp) {
                        tabs.forEachIndexed { i, t ->
                            NavigationBarItem(
                                selected = tab == i && detail == null,
                                onClick = { tab = i; detail = null },
                                icon = { Icon(t.icon, t.label) },
                                label = { Text(t.label) },
                                colors = NavigationBarItemDefaults.colors(
                                    selectedIconColor = accent, selectedTextColor = accent,
                                    indicatorColor = accent.copy(alpha = 0.16f),
                                    unselectedIconColor = Pm.TextFaint, unselectedTextColor = Pm.TextFaint,
                                ),
                            )
                        }
                    }
                }
            }
            if (current != null && expand.value > 0.001f) {
                NowPlayingScreen(expand, heightPx)
            }
            SnackbarHost(snackbar, Modifier.align(Alignment.BottomCenter).navigationBarsPadding().padding(bottom = 140.dp))
        }
    }
}

/** Garante contraste da cor da capa sobre o fundo escuro. */
private fun boost(c: Color): Color {
    val hsv = FloatArray(3)
    android.graphics.Color.colorToHSV(android.graphics.Color.argb(255, (c.red * 255).toInt(), (c.green * 255).toInt(), (c.blue * 255).toInt()), hsv)
    hsv[1] = hsv[1].coerceIn(0.35f, 0.85f)
    hsv[2] = hsv[2].coerceAtLeast(0.78f)
    return Color(android.graphics.Color.HSVToColor(hsv))
}

@Composable
private fun PermissionPrompt(onRequest: () -> Unit) {
    Column(
        Modifier.fillMaxSize().padding(32.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Icon(Icons.Rounded.LibraryMusic, null, tint = LocalAccent.current, modifier = Modifier.padding(bottom = 16.dp).height(56.dp).fillMaxWidth())
        Text("Preciso ler suas músicas", style = MaterialTheme.typography.headlineMedium, textAlign = TextAlign.Center)
        Spacer(Modifier.height(8.dp))
        Text(
            "O Lume Player procura músicas em MP3, FLAC, WAV, M4A, AAC, Opus, OGG, WMA e APE nas pastas do aparelho. A leitura é local.",
            color = Pm.TextDim, textAlign = TextAlign.Center,
        )
        Spacer(Modifier.height(24.dp))
        Button(onClick = onRequest) { Text("Permitir acesso") }
    }
}
