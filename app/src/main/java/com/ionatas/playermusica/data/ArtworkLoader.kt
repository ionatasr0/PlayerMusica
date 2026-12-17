package com.ionatas.playermusica.data

import android.content.ContentUris
import android.content.Context
import android.graphics.Bitmap
import android.net.Uri
import android.os.Build
import android.util.LruCache
import android.util.Size
import androidx.palette.graphics.Palette
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.sync.Semaphore
import kotlinx.coroutines.sync.withPermit
import kotlinx.coroutines.withContext

/** Capas: cache em memória limitado (~1/8 da heap) + leitura limitada em paralelo. */
class ArtworkLoader(private val context: Context) {

    private val cache = object : LruCache<String, Bitmap>((Runtime.getRuntime().maxMemory() / 8 / 1024).toInt()) {
        override fun sizeOf(key: String, value: Bitmap) = value.byteCount / 1024
    }
    private val missing = HashSet<String>()
    private val accents = LruCache<String, Int>(256)
    private val gate = Semaphore(4)

    private fun key(t: Track, size: Int) = "${t.albumId}:${t.id}:$size"

    fun cached(t: Track, size: Int): Bitmap? = cache.get(key(t, size))

    suspend fun load(t: Track, size: Int): Bitmap? {
        val k = key(t, size)
        cache.get(k)?.let { return it }
        synchronized(missing) { if (k in missing) return null }
        return gate.withPermit {
            withContext(Dispatchers.IO) {
                cache.get(k) ?: (loadSystem(t, size) ?: loadEmbedded(t, size))?.also { cache.put(k, it) }
                    ?: run { synchronized(missing) { missing += k }; null }
            }
        }
    }

    private fun loadSystem(t: Track, size: Int): Bitmap? = runCatching {
        if (t.uri.scheme != "content") return null
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            context.contentResolver.loadThumbnail(t.uri, Size(size, size), null)
        } else {
            val art = ContentUris.withAppendedId(Uri.parse("content://media/external/audio/albumart"), t.albumId)
            context.contentResolver.openInputStream(art)?.use { s ->
                val bytes = s.readBytes()
                TagReader.decodePicture(bytes, size)
            }
        }
    }.getOrNull()

    private fun loadEmbedded(t: Track, size: Int): Bitmap? {
        val pic = TagReader.read(context, t, wantPicture = true).picture ?: return null
        return TagReader.decodePicture(pic, size)
    }

    /** Cor de destaque extraída da capa (para o tema dinâmico do player). */
    suspend fun accent(t: Track): Int? {
        val k = "${t.albumId}:${t.id}"
        accents.get(k)?.let { return it }
        val bmp = load(t, 256) ?: return null
        return withContext(Dispatchers.Default) {
            val p = Palette.from(bmp).maximumColorCount(16).generate()
            val sw = p.vibrantSwatch ?: p.lightVibrantSwatch ?: p.dominantSwatch ?: p.mutedSwatch
            sw?.rgb?.also { accents.put(k, it) }
        }
    }
}
