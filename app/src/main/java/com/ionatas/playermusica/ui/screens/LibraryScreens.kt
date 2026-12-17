package com.ionatas.playermusica.ui.screens

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.expandVertically
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.shrinkVertically
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.ArrowBack
import androidx.compose.material.icons.rounded.ArrowDownward
import androidx.compose.material.icons.rounded.ArrowUpward
import androidx.compose.material.icons.rounded.Close
import androidx.compose.material.icons.rounded.Folder
import androidx.compose.material.icons.rounded.PlayArrow
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.Search
import androidx.compose.material.icons.rounded.Shuffle
import androidx.compose.material.icons.automirrored.rounded.Sort
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextField
import androidx.compose.material3.TextFieldDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.ionatas.playermusica.PlayerApp
import com.ionatas.playermusica.data.Album
import com.ionatas.playermusica.data.Artist
import com.ionatas.playermusica.data.Library
import com.ionatas.playermusica.data.SortMode
import com.ionatas.playermusica.data.Track
import com.ionatas.playermusica.ui.components.Artwork
import com.ionatas.playermusica.ui.components.MenuAction
import com.ionatas.playermusica.ui.components.TrackRow
import com.ionatas.playermusica.ui.components.formatTime
import com.ionatas.playermusica.ui.theme.LocalAccent
import com.ionatas.playermusica.ui.theme.Pm
import kotlinx.coroutines.launch

// ===================================================================== cabeçalho
@Composable
private fun Header(title: String, query: String?, onQuery: (String?) -> Unit, actions: @Composable () -> Unit = {}) {
    Column(Modifier.statusBarsPadding().padding(start = 20.dp, end = 8.dp, top = 12.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(title, style = MaterialTheme.typography.headlineLarge, modifier = Modifier.weight(1f))
            IconButton(onClick = { onQuery(if (query == null) "" else null) }) {
                Icon(if (query == null) Icons.Rounded.Search else Icons.Rounded.Close, "Buscar")
            }
            actions()
        }
        AnimatedVisibility(query != null, enter = expandVertically() + fadeIn(), exit = shrinkVertically() + fadeOut()) {
            TextField(
                value = query.orEmpty(), onValueChange = { onQuery(it) },
                placeholder = { Text("Buscar músicas, artistas, álbuns") },
                singleLine = true,
                leadingIcon = { Icon(Icons.Rounded.Search, null) },
                shape = RoundedCornerShape(14.dp),
                colors = TextFieldDefaults.colors(
                    focusedContainerColor = Pm.SurfaceHigh, unfocusedContainerColor = Pm.SurfaceHigh,
                    focusedIndicatorColor = Color.Transparent, unfocusedIndicatorColor = Color.Transparent,
                ),
                modifier = Modifier.fillMaxWidth().padding(end = 12.dp, top = 4.dp, bottom = 8.dp),
            )
        }
    }
}

private fun Track.matches(q: String) = q.isBlank() || title.contains(q, true) || artist.contains(q, true) || album.contains(q, true)

@Composable
private fun Loading(library: Library) {
    if (library.loading) Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) { CircularProgressIndicator(color = LocalAccent.current) }
    else Box(Modifier.fillMaxSize().padding(32.dp), contentAlignment = Alignment.Center) {
        Text("Nenhuma música encontrada nas pastas do aparelho.", color = Pm.TextDim)
    }
}

fun trackMenu(t: Track, all: List<Track> = listOf(t)): List<MenuAction> {
    val p = PlayerApp.instance.player
    return listOf(
        MenuAction("Tocar a seguir") { p.addNext(t) },
        MenuAction("Adicionar à fila") { p.addToQueue(listOf(t)) },
    )
}

// ===================================================================== FAIXAS
@OptIn(ExperimentalFoundationApi::class)
@Composable
fun TracksTab(library: Library) {
    val app = PlayerApp.instance
    val player = app.player
    val scope = rememberCoroutineScope()
    var query by rememberSaveable { mutableStateOf<String?>(null) }
    var sort by rememberSaveable { mutableStateOf(SortMode.TITLE) }
    var desc by rememberSaveable { mutableStateOf(false) }
    var folder by rememberSaveable { mutableStateOf<String?>(null) }
    val queue by player.queue.collectAsState()
    val index by player.index.collectAsState()
    val currentId = queue.getOrNull(index)?.track?.id

    val tracks = remember(library, sort, desc, folder, query) {
        app.library.sorted(library.tracks.filter { (folder == null || it.folder == folder) && it.matches(query.orEmpty()) }, sort, desc)
    }

    Column(Modifier.fillMaxSize()) {
        Header("Faixas", query, { query = it }) {
            IconButton(onClick = { scope.launch { app.library.refresh() } }) { Icon(Icons.Rounded.Refresh, "Atualizar biblioteca") }
        }
        if (library.tracks.isEmpty()) { Loading(library); return@Column }
        // chips: pasta + ordenação
        Row(Modifier.padding(horizontal = 16.dp, vertical = 4.dp), verticalAlignment = Alignment.CenterVertically) {
            var folderMenu by remember { mutableStateOf(false) }
            var sortMenu by remember { mutableStateOf(false) }
            Box {
                Chip(Icons.Rounded.Folder, folder ?: "Todas as pastas") { folderMenu = true }
                DropdownMenu(expanded = folderMenu, onDismissRequest = { folderMenu = false }) {
                    DropdownMenuItem(text = { Text("Todas as pastas") }, onClick = { folder = null; folderMenu = false })
                    library.folders.forEach { f ->
                        DropdownMenuItem(text = { Text(f) }, onClick = { folder = f; folderMenu = false })
                    }
                }
            }
            Spacer(Modifier.width(8.dp))
            Box {
                Chip(Icons.AutoMirrored.Rounded.Sort, sort.label) { sortMenu = true }
                DropdownMenu(expanded = sortMenu, onDismissRequest = { sortMenu = false }) {
                    SortMode.entries.forEach { m ->
                        DropdownMenuItem(text = { Text(m.label, fontWeight = if (m == sort) FontWeight.Bold else null) }, onClick = { sort = m; sortMenu = false })
                    }
                }
            }
            IconButton(onClick = { desc = !desc }) {
                Icon(if (desc) Icons.Rounded.ArrowDownward else Icons.Rounded.ArrowUpward, "Inverter ordem", tint = Pm.TextDim)
            }
            Spacer(Modifier.weight(1f))
            Text("${tracks.size}", color = Pm.TextFaint, style = MaterialTheme.typography.labelSmall)
        }
        PlayButtons(
            onPlay = { player.playTracks(tracks, 0) },
            onShuffle = { player.playTracks(tracks, -1, shuffled = true) },
            enabled = tracks.isNotEmpty(),
        )
        LazyColumn(Modifier.fillMaxSize(), contentPadding = PaddingValues(bottom = 16.dp)) {
            itemsIndexed(tracks, key = { _, t -> t.id }) { i, t ->
                TrackRow(t, isCurrent = t.id == currentId, onClick = { player.playTracks(tracks, i) },
                    menu = trackMenu(t), modifier = Modifier.animateItem())
            }
        }
    }
}

@Composable
private fun Chip(icon: androidx.compose.ui.graphics.vector.ImageVector, text: String, onClick: () -> Unit) {
    Row(
        Modifier.clip(RoundedCornerShape(50)).background(Pm.SurfaceHigh).clickable(onClick = onClick).padding(horizontal = 12.dp, vertical = 7.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Icon(icon, null, Modifier.size(16.dp), tint = LocalAccent.current)
        Spacer(Modifier.width(6.dp))
        Text(text, style = MaterialTheme.typography.labelLarge, maxLines = 1, overflow = TextOverflow.Ellipsis, modifier = Modifier.padding(end = 2.dp))
    }
}

@Composable
fun PlayButtons(onPlay: () -> Unit, onShuffle: () -> Unit, enabled: Boolean = true) {
    val accent = LocalAccent.current
    Row(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp), horizontalArrangement = Arrangement.spacedBy(10.dp)) {
        Button(
            onClick = onPlay, enabled = enabled, modifier = Modifier.weight(1f).height(46.dp),
            colors = ButtonDefaults.buttonColors(containerColor = accent, contentColor = Color(0xFF111111)),
        ) { Icon(Icons.Rounded.PlayArrow, null); Spacer(Modifier.width(6.dp)); Text("Tocar", fontWeight = FontWeight.SemiBold) }
        FilledTonalButton(
            onClick = onShuffle, enabled = enabled, modifier = Modifier.weight(1f).height(46.dp),
            colors = ButtonDefaults.filledTonalButtonColors(containerColor = Pm.SurfaceHigh, contentColor = Pm.Text),
        ) { Icon(Icons.Rounded.Shuffle, null); Spacer(Modifier.width(6.dp)); Text("Aleatório") }
    }
}

// ===================================================================== ARTISTAS
@Composable
fun ArtistsTab(library: Library, onArtist: (Artist) -> Unit) {
    var query by rememberSaveable { mutableStateOf<String?>(null) }
    val list = remember(library, query) { library.artists.filter { query.isNullOrBlank() || it.name.contains(query!!, true) } }
    Column(Modifier.fillMaxSize()) {
        Header("Artistas", query, { query = it })
        if (library.tracks.isEmpty()) { Loading(library); return@Column }
        LazyColumn(Modifier.fillMaxSize(), contentPadding = PaddingValues(bottom = 16.dp)) {
            items(list, key = { it.name }) { a ->
                Row(
                    Modifier.fillMaxWidth().clickable { onArtist(a) }.padding(horizontal = 16.dp, vertical = 8.dp).animateItem(),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Artwork(a.cover, Modifier.size(56.dp), size = 128, shape = CircleShape)
                    Spacer(Modifier.width(14.dp))
                    Column(Modifier.weight(1f)) {
                        Text(a.name, style = MaterialTheme.typography.titleMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                        Text(
                            "${a.albums.size} ${if (a.albums.size == 1) "álbum" else "álbuns"} • ${a.tracks.size} ${if (a.tracks.size == 1) "faixa" else "faixas"}",
                            color = Pm.TextDim, style = MaterialTheme.typography.bodySmall,
                        )
                    }
                }
            }
        }
    }
}

// ===================================================================== ÁLBUNS
@Composable
fun AlbumsTab(library: Library, onAlbum: (Album) -> Unit) {
    var query by rememberSaveable { mutableStateOf<String?>(null) }
    val list = remember(library, query) {
        library.albums.filter { query.isNullOrBlank() || it.title.contains(query!!, true) || it.artist.contains(query!!, true) }
    }
    Column(Modifier.fillMaxSize()) {
        Header("Álbuns", query, { query = it })
        if (library.tracks.isEmpty()) { Loading(library); return@Column }
        LazyVerticalGrid(
            columns = GridCells.Adaptive(150.dp),
            contentPadding = PaddingValues(start = 16.dp, end = 16.dp, bottom = 16.dp, top = 4.dp),
            horizontalArrangement = Arrangement.spacedBy(14.dp),
            verticalArrangement = Arrangement.spacedBy(18.dp),
            modifier = Modifier.fillMaxSize(),
        ) {
            items(list, key = { "${it.id}:${it.title}" }) { a -> AlbumCard(a, Modifier.animateItem()) { onAlbum(a) } }
        }
    }
}

@Composable
fun AlbumCard(a: Album, modifier: Modifier = Modifier, onClick: () -> Unit) {
    Column(modifier.clip(RoundedCornerShape(14.dp)).clickable(onClick = onClick)) {
        Artwork(a.cover, Modifier.fillMaxWidth().aspectRatio(1f), size = 384, shape = RoundedCornerShape(14.dp))
        Spacer(Modifier.height(8.dp))
        Text(a.title, style = MaterialTheme.typography.titleSmall, maxLines = 1, overflow = TextOverflow.Ellipsis, modifier = Modifier.padding(horizontal = 2.dp))
        Text(a.artist, style = MaterialTheme.typography.bodySmall, color = Pm.TextDim, maxLines = 1, overflow = TextOverflow.Ellipsis, modifier = Modifier.padding(horizontal = 2.dp))
    }
}

// ===================================================================== DETALHES
@Composable
private fun DetailTop(onBack: () -> Unit) {
    Row(Modifier.statusBarsPadding().padding(4.dp)) {
        IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Rounded.ArrowBack, "Voltar") }
    }
}

@Composable
fun AlbumDetailScreen(album: Album, onBack: () -> Unit) {
    val player = PlayerApp.instance.player
    val queue by player.queue.collectAsState()
    val index by player.index.collectAsState()
    val currentId = queue.getOrNull(index)?.track?.id
    val accent = LocalAccent.current
    LazyColumn(Modifier.fillMaxSize(), contentPadding = PaddingValues(bottom = 16.dp)) {
        item { DetailTop(onBack) }
        item {
            Column(Modifier.fillMaxWidth().padding(horizontal = 24.dp), horizontalAlignment = Alignment.CenterHorizontally) {
                Artwork(album.cover, Modifier.fillMaxWidth(0.66f).aspectRatio(1f), size = 768, shape = RoundedCornerShape(18.dp))
                Spacer(Modifier.height(16.dp))
                Text(album.title, style = MaterialTheme.typography.headlineMedium, maxLines = 2, overflow = TextOverflow.Ellipsis)
                Text(album.artist, color = accent, style = MaterialTheme.typography.titleMedium)
                Text("${album.tracks.size} faixas • ${formatTime(album.durationMs)}", color = Pm.TextDim, style = MaterialTheme.typography.bodySmall)
            }
        }
        item { PlayButtons(onPlay = { player.playTracks(album.tracks, 0) }, onShuffle = { player.playTracks(album.tracks, -1, true) }) }
        itemsIndexed(album.tracks, key = { _, t -> t.id }) { i, t ->
            TrackRow(t, t.id == currentId, onClick = { player.playTracks(album.tracks, i) }, menu = trackMenu(t),
                leading = {
                    Box(Modifier.size(32.dp), contentAlignment = Alignment.Center) {
                        Text(if (t.trackNumber % 1000 > 0) "${t.trackNumber % 1000}" else "${i + 1}", color = if (t.id == currentId) accent else Pm.TextFaint)
                    }
                })
        }
    }
}

@Composable
fun ArtistDetailScreen(artist: Artist, onBack: () -> Unit, onAlbum: (Album) -> Unit) {
    val player = PlayerApp.instance.player
    val queue by player.queue.collectAsState()
    val index by player.index.collectAsState()
    val currentId = queue.getOrNull(index)?.track?.id
    LazyColumn(Modifier.fillMaxSize(), contentPadding = PaddingValues(bottom = 16.dp)) {
        item { DetailTop(onBack) }
        item {
            Column(Modifier.fillMaxWidth(), horizontalAlignment = Alignment.CenterHorizontally) {
                Artwork(artist.cover, Modifier.size(180.dp), size = 512, shape = CircleShape)
                Spacer(Modifier.height(14.dp))
                Text(artist.name, style = MaterialTheme.typography.headlineMedium)
                Text("${artist.tracks.size} faixas", color = Pm.TextDim, style = MaterialTheme.typography.bodySmall)
            }
        }
        item { PlayButtons(onPlay = { player.playTracks(artist.tracks, 0) }, onShuffle = { player.playTracks(artist.tracks, -1, true) }) }
        if (artist.albums.isNotEmpty()) {
            item { Text("Álbuns", style = MaterialTheme.typography.titleLarge, modifier = Modifier.padding(start = 16.dp, top = 8.dp, bottom = 8.dp)) }
            item {
                LazyRow(contentPadding = PaddingValues(horizontal = 16.dp), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    items(artist.albums, key = { "${it.id}:${it.title}" }) { a -> AlbumCard(a, Modifier.width(140.dp)) { onAlbum(a) } }
                }
            }
        }
        item { Text("Faixas", style = MaterialTheme.typography.titleLarge, modifier = Modifier.padding(start = 16.dp, top = 16.dp, bottom = 4.dp)) }
        itemsIndexed(artist.tracks, key = { _, t -> t.id }) { i, t ->
            TrackRow(t, t.id == currentId, onClick = { player.playTracks(artist.tracks, i) }, menu = trackMenu(t))
        }
    }
}
