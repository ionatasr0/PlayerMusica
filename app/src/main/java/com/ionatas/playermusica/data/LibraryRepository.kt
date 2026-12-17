package com.ionatas.playermusica.data

import android.content.ContentUris
import android.content.Context
import android.database.Cursor
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import com.ionatas.playermusica.engine.NativeEngine
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.withContext
import java.io.File
import java.text.Collator
import java.util.Locale

/**
 * Lê as músicas do aparelho: índice do MediaStore + varredura própria das pastas
 * (pega formatos que o MediaStore às vezes ignora, como .ape e .opus).
 */
class LibraryRepository(private val context: Context) {

    private val _library = MutableStateFlow(Library())
    val library: StateFlow<Library> = _library

    private val collator = Collator.getInstance(Locale("pt", "BR")).apply { strength = Collator.PRIMARY }

    /** Arquivos .webm/.mkv que o MediaStore identificou como vídeo (ficam fora da biblioteca). */
    private val videos = HashSet<String>()

    suspend fun refresh() = withContext(Dispatchers.IO) {
        val byPath = LinkedHashMap<String, Track>()
        videos.clear()
        runCatching { queryAudio(byPath) }
        runCatching { queryFiles(byPath) }
        runCatching { walkFolders(byPath) }
        val tracks = byPath.values
            .filter { it.ext in NativeEngine.KNOWN || it.ext.isEmpty() }
            .filter { !isSystemSound(it) }
            .sortedWith { a, b -> collator.compare(a.title, b.title) }
        _library.value = build(tracks)
    }

    private fun isSystemSound(t: Track): Boolean {
        val p = t.path.lowercase()
        return listOf("/notifications/", "/ringtones/", "/alarms/", "/ui/", "/recordings/call").any { p.contains(it) } ||
            (t.durationMs in 1..9_999)
    }

    private fun build(tracks: List<Track>): Library {
        val albums = tracks.groupBy { it.albumId to it.album }
            .map { (k, list) ->
                val sorted = list.sortedWith(compareBy<Track>({ it.trackNumber % 1000 == 0 }, { it.trackNumber % 1000 }).thenComparator { a, b -> collator.compare(a.title, b.title) })
                val artist = list.groupingBy { it.artist }.eachCount().maxByOrNull { it.value }?.key ?: UNKNOWN_ARTIST
                Album(k.first, k.second, artist, sorted)
            }
            .sortedWith { a, b -> collator.compare(a.title, b.title) }
        val artists = tracks.groupBy { it.artist }
            .map { (name, list) -> Artist(name, list, albums.filter { a -> a.tracks.any { it.artist == name } }) }
            .sortedWith { a, b -> collator.compare(a.name, b.name) }
        val folders = tracks.map { it.folder }.distinct().sortedWith { a, b -> collator.compare(a, b) }
        return Library(tracks, albums, artists, folders, loading = false)
    }

    // ---------------------------------------------------------------- MediaStore
    private fun queryAudio(out: MutableMap<String, Track>) {
        val uri = MediaStore.Audio.Media.EXTERNAL_CONTENT_URI
        val proj = arrayOf(
            MediaStore.Audio.Media._ID, MediaStore.Audio.Media.TITLE, MediaStore.Audio.Media.ARTIST,
            MediaStore.Audio.Media.ALBUM, MediaStore.Audio.Media.ALBUM_ID, MediaStore.Audio.Media.DURATION,
            MediaStore.Audio.Media.DATA, MediaStore.Audio.Media.TRACK, MediaStore.Audio.Media.DATE_ADDED,
            MediaStore.Audio.Media.SIZE, MediaStore.Audio.Media.DISPLAY_NAME,
        )
        context.contentResolver.query(uri, proj, null, null, null)?.use { c ->
            while (c.moveToNext()) {
                val t = trackFromCursor(c, uri) ?: continue
                out[t.path] = t
            }
        }
    }

    /** Arquivos que o MediaStore conhece mas não classificou como áudio (ex.: .ape). */
    private fun queryFiles(out: MutableMap<String, Track>) {
        val uri = MediaStore.Files.getContentUri("external")
        val exts = NativeEngine.KNOWN
        val sel = exts.joinToString(" OR ") { "${MediaStore.Files.FileColumns.DATA} LIKE ?" }
        val args = exts.map { "%.$it" }.toTypedArray()
        val proj = mutableListOf(
            MediaStore.Files.FileColumns._ID, MediaStore.Files.FileColumns.DATA,
            MediaStore.Files.FileColumns.SIZE, MediaStore.Files.FileColumns.DATE_ADDED,
            MediaStore.Files.FileColumns.DISPLAY_NAME, MediaStore.MediaColumns.WIDTH,
        )
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) proj += MediaStore.MediaColumns.DURATION
        context.contentResolver.query(uri, proj.toTypedArray(), sel, args, null)?.use { c ->
            val iId = c.getColumnIndexOrThrow(MediaStore.Files.FileColumns._ID)
            val iData = c.getColumnIndexOrThrow(MediaStore.Files.FileColumns.DATA)
            val iSize = c.getColumnIndexOrThrow(MediaStore.Files.FileColumns.SIZE)
            val iDate = c.getColumnIndexOrThrow(MediaStore.Files.FileColumns.DATE_ADDED)
            val iWidth = c.getColumnIndex(MediaStore.MediaColumns.WIDTH)
            val iDur = c.getColumnIndex("duration")
            while (c.moveToNext()) {
                val path = c.getString(iData) ?: continue
                if (out.containsKey(path)) continue
                // WebM/Matroska com imagem é vídeo, não música
                if (path.substringAfterLast('.').lowercase() in VIDEO_CAPABLE &&
                    iWidth >= 0 && !c.isNull(iWidth) && c.getInt(iWidth) > 0) {
                    videos += path
                    continue
                }
                val id = c.getLong(iId)
                val dur = if (iDur >= 0 && !c.isNull(iDur)) c.getLong(iDur) else 0L
                out[path] = fileTrack(ContentUris.withAppendedId(uri, id), id, path, c.getLong(iSize), c.getLong(iDate), dur)
            }
        }
    }

    /** Varredura direta das pastas (funciona com acesso legado: Android 8–10). */
    private fun walkFolders(out: MutableMap<String, Track>) {
        if (Build.VERSION.SDK_INT > Build.VERSION_CODES.Q) return
        val roots = listOf(Environment.DIRECTORY_MUSIC, Environment.DIRECTORY_DOWNLOADS)
            .map { @Suppress("DEPRECATION") Environment.getExternalStoragePublicDirectory(it) }
        for (root in roots) {
            if (!root.canRead()) continue
            root.walkTopDown().maxDepth(6).filter { it.isFile }.forEach { f ->
                val ext = f.extension.lowercase()
                if (ext in NativeEngine.KNOWN && !out.containsKey(f.absolutePath) && f.absolutePath !in videos) {
                    out[f.absolutePath] = fileTrack(Uri.fromFile(f), f.absolutePath.hashCode().toLong(), f.absolutePath, f.length(), f.lastModified() / 1000)
                }
            }
        }
    }

    private fun fileTrack(uri: Uri, id: Long, path: String, size: Long, date: Long, durationMs: Long = 0): Track {
        val name = path.substringAfterLast('/').substringBeforeLast('.')
        val folder = path.substringBeforeLast('/').substringAfterLast('/')
        // "Artista - Título.ext" é o padrão mais comum de nome de arquivo
        val parts = name.split(" - ", limit = 2)
        val (artist, title) = if (parts.size == 2) parts[0].trim() to parts[1].trim() else UNKNOWN_ARTIST to name
        return Track(id, uri, title, artist, folder, folder.hashCode().toLong(), durationMs, path, folder, 0, date, size)
    }

    private fun trackFromCursor(c: Cursor, base: Uri): Track? {
        val id = c.getLong(c.getColumnIndexOrThrow(MediaStore.Audio.Media._ID))
        val path = c.getString(c.getColumnIndexOrThrow(MediaStore.Audio.Media.DATA)) ?: return null
        val display = c.getString(c.getColumnIndexOrThrow(MediaStore.Audio.Media.DISPLAY_NAME)) ?: path.substringAfterLast('/')
        val rawTitle = c.getString(c.getColumnIndexOrThrow(MediaStore.Audio.Media.TITLE))
        val title = if (rawTitle.isNullOrBlank()) display.substringBeforeLast('.') else rawTitle
        var artist = c.getString(c.getColumnIndexOrThrow(MediaStore.Audio.Media.ARTIST))
            ?.takeUnless { it.isBlank() || it == "<unknown>" } ?: UNKNOWN_ARTIST
        var finalTitle = title
        // sem tags: tenta o padrão "Artista - Título" do nome do arquivo
        if (artist == UNKNOWN_ARTIST && title.contains(" - ")) {
            artist = title.substringBefore(" - ").trim()
            finalTitle = title.substringAfter(" - ").trim()
        }
        val folder = path.substringBeforeLast('/').substringAfterLast('/')
        val album = c.getString(c.getColumnIndexOrThrow(MediaStore.Audio.Media.ALBUM))
            ?.takeUnless { it.isBlank() || it == "<unknown>" } ?: folder
        return Track(
            id = id,
            uri = ContentUris.withAppendedId(base, id),
            title = finalTitle,
            artist = artist,
            album = album,
            albumId = c.getLong(c.getColumnIndexOrThrow(MediaStore.Audio.Media.ALBUM_ID)),
            durationMs = c.getLong(c.getColumnIndexOrThrow(MediaStore.Audio.Media.DURATION)),
            path = path,
            folder = folder,
            trackNumber = c.getInt(c.getColumnIndexOrThrow(MediaStore.Audio.Media.TRACK)),
            dateAdded = c.getLong(c.getColumnIndexOrThrow(MediaStore.Audio.Media.DATE_ADDED)),
            sizeBytes = c.getLong(c.getColumnIndexOrThrow(MediaStore.Audio.Media.SIZE)),
        )
    }

    fun sorted(tracks: List<Track>, mode: SortMode, descending: Boolean): List<Track> {
        val cmp: Comparator<Track> = when (mode) {
            SortMode.TITLE -> Comparator { a, b -> collator.compare(a.title, b.title) }
            SortMode.ARTIST -> Comparator<Track> { a, b -> collator.compare(a.artist, b.artist) }.thenComparator { a, b -> collator.compare(a.title, b.title) }
            SortMode.ALBUM -> Comparator<Track> { a, b -> collator.compare(a.album, b.album) }.thenBy { it.trackNumber % 1000 }
            SortMode.DATE_ADDED -> compareBy { it.dateAdded }
            SortMode.DURATION -> compareBy { it.durationMs }
            SortMode.FOLDER -> Comparator<Track> { a, b -> collator.compare(a.folder, b.folder) }.thenComparator { a, b -> collator.compare(a.title, b.title) }
        }
        return if (descending) tracks.sortedWith(cmp.reversed()) else tracks.sortedWith(cmp)
    }

    fun findById(id: Long): Track? = _library.value.tracks.firstOrNull { it.id == id }

    companion object {
        const val UNKNOWN_ARTIST = "Artista desconhecido"
        private val VIDEO_CAPABLE = setOf("webm", "mka")
    }
}
