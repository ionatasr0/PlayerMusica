package com.ionatas.playermusica.data

import android.net.Uri
import com.ionatas.playermusica.engine.NativeEngine

data class Track(
    val id: Long,
    val uri: Uri,
    val title: String,
    val artist: String,
    val album: String,
    val albumId: Long,
    val durationMs: Long,
    val path: String,
    val folder: String,
    val trackNumber: Int,
    val dateAdded: Long,
    val sizeBytes: Long,
) {
    val ext: String get() = path.substringAfterLast('.', "").lowercase()
    /** O motor próprio já decodifica este formato? */
    val supported: Boolean get() = ext in NativeEngine.SUPPORTED || ext.isEmpty()
    val formatLabel: String get() = when (ext) {
        "opus" -> "OPUS"; "oga", "ogg" -> "OGG"; "webm" -> "WEBM"; "mka" -> "MKA"; else -> ext.uppercase()
    }
}

data class Album(val id: Long, val title: String, val artist: String, val tracks: List<Track>) {
    val cover: Track get() = tracks.first()
    val durationMs: Long get() = tracks.sumOf { it.durationMs }
}

data class Artist(val name: String, val tracks: List<Track>, val albums: List<Album>) {
    val cover: Track get() = tracks.first()
}

enum class SortMode(val label: String) {
    TITLE("Título"), ARTIST("Artista"), ALBUM("Álbum"), DATE_ADDED("Adicionadas"), DURATION("Duração"), FOLDER("Pasta")
}

data class Library(
    val tracks: List<Track> = emptyList(),
    val albums: List<Album> = emptyList(),
    val artists: List<Artist> = emptyList(),
    val folders: List<String> = emptyList(),
    val loading: Boolean = true,
)
