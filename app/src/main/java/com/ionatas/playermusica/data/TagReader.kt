package com.ionatas.playermusica.data

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import java.io.File
import java.io.InputStream
import java.nio.charset.Charset

/**
 * Leitor de tags próprio: letras (ID3v2 USLT/SYLT, FLAC Vorbis Comment, arquivo .lrc)
 * e capa embutida (ID3v2 APIC, FLAC PICTURE).
 */
object TagReader {

    data class Result(val lyrics: String? = null, val synced: List<LyricLine>? = null, val picture: ByteArray? = null)

    fun read(context: Context, track: Track, wantPicture: Boolean): Result {
        val r = runCatching {
            context.contentResolver.openInputStream(track.uri)?.use { input ->
                val head = ByteArray(4)
                if (input.readFully(head) < 4) return@use Result()
                when {
                    head.startsWith("ID3") -> readId3(input, head, wantPicture)
                    head.startsWith("fLaC") -> readFlac(input, wantPicture)
                    else -> Result()
                }
            } ?: Result()
        }.getOrDefault(Result())
        return r
    }

    /** Letra sincronizada de um .lrc ao lado do arquivo (mesmo nome). */
    fun readSidecarLrc(track: Track): String? = runCatching {
        val base = track.path.substringBeforeLast('.')
        listOf("$base.lrc", "$base.LRC").map(::File).firstOrNull { it.canRead() }?.readText()
    }.getOrNull()

    fun decodePicture(bytes: ByteArray, maxSize: Int): Bitmap? = runCatching {
        val o = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeByteArray(bytes, 0, bytes.size, o)
        var sample = 1
        while (o.outWidth / (sample * 2) >= maxSize && o.outHeight / (sample * 2) >= maxSize) sample *= 2
        BitmapFactory.decodeByteArray(bytes, 0, bytes.size, BitmapFactory.Options().apply { inSampleSize = sample })
    }.getOrNull()

    // ------------------------------------------------------------------ ID3v2
    private fun readId3(input: InputStream, head: ByteArray, wantPicture: Boolean): Result {
        val h = ByteArray(6)
        input.readFully(h)
        val version = head[3].toInt()
        val flags = h[1].toInt()
        val size = syncsafe(h, 2)
        if (size <= 0 || size > 64 * 1024 * 1024) return Result()
        val tag = ByteArray(size)
        val got = input.readFully(tag)
        var data = tag.copyOf(got)
        if (flags and 0x80 != 0 && version < 4) data = unsync(data)
        var p = 0
        if (flags and 0x40 != 0) {  // header estendido
            p = if (version >= 4) syncsafe(data, 0) else (be32(data, 0) + 4)
        }
        var lyrics: String? = null
        var synced: List<LyricLine>? = null
        var picture: ByteArray? = null
        val idLen = if (version == 2) 3 else 4
        val hdrLen = if (version == 2) 6 else 10
        while (p + hdrLen <= data.size) {
            val id = String(data, p, idLen, Charsets.ISO_8859_1)
            if (id[0] == '\u0000') break
            val fsize = when (version) {
                2 -> (data[p + 3].u shl 16) or (data[p + 4].u shl 8) or data[p + 5].u
                4 -> syncsafe(data, p + 4)
                else -> be32(data, p + 4)
            }
            val fflags = if (version >= 3) (data[p + 9].u) else 0
            val start = p + hdrLen
            if (fsize <= 0 || start + fsize > data.size) break
            var body = data.copyOfRange(start, start + fsize)
            if (version == 4 && fflags and 0x02 != 0) body = unsync(body)
            if (version == 4 && fflags and 0x01 != 0 && body.size > 4) body = body.copyOfRange(4, body.size)
            when (id) {
                "USLT", "ULT" -> if (lyrics == null) lyrics = parseUslt(body)
                "SYLT", "SLT" -> if (synced == null) synced = parseSylt(body)
                "APIC" -> if (wantPicture && picture == null) picture = parseApic(body, false)
                "PIC" -> if (wantPicture && picture == null) picture = parseApic(body, true)
            }
            p = start + fsize
        }
        return Result(lyrics, synced, picture)
    }

    private fun parseUslt(b: ByteArray): String? {
        if (b.size < 5) return null
        val enc = b[0].toInt()
        var p = 4                                   // encoding + idioma (3)
        p = skipString(b, p, enc)                   // descrição
        return decode(b, p, b.size, enc).trim().ifBlank { null }
    }

    private fun parseSylt(b: ByteArray): List<LyricLine>? {
        if (b.size < 7) return null
        val enc = b[0].toInt()
        val format = b[4].toInt()                   // 2 = milissegundos
        if (format != 2) return null
        var p = skipString(b, 6, enc)
        val lines = ArrayList<LyricLine>()
        while (p < b.size) {
            val end = findTerminator(b, p, enc)
            val text = decode(b, p, end, enc)
            p = end + if (enc == 1 || enc == 2) 2 else 1
            if (p + 4 > b.size) break
            val t = be32(b, p).toLong()
            p += 4
            lines += LyricLine(t, text.trim('\n', '\r', ' '))
        }
        return lines.filter { it.text.isNotBlank() }.sortedBy { it.timeMs }.ifEmpty { null }
    }

    private fun parseApic(b: ByteArray, v22: Boolean): ByteArray? {
        if (b.size < 4) return null
        val enc = b[0].toInt()
        var p = 1
        if (v22) p += 3 else { while (p < b.size && b[p] != 0.toByte()) p++; p++ }   // mime
        p++                                         // tipo da imagem
        p = skipString(b, p, enc)                   // descrição
        return if (p < b.size) b.copyOfRange(p, b.size) else null
    }

    // ------------------------------------------------------------------ FLAC
    private fun readFlac(input: InputStream, wantPicture: Boolean): Result {
        var lyrics: String? = null
        var picture: ByteArray? = null
        var last = false
        val bh = ByteArray(4)
        while (!last) {
            if (input.readFully(bh) < 4) break
            last = bh[0].toInt() and 0x80 != 0
            val type = bh[0].toInt() and 0x7f
            val len = (bh[1].u shl 16) or (bh[2].u shl 8) or bh[3].u
            when {
                type == 4 -> {                      // VORBIS_COMMENT
                    val b = ByteArray(len); input.readFully(b)
                    var p = 0
                    val vlen = le32(b, p); p += 4 + vlen
                    val n = le32(b, p); p += 4
                    repeat(n) {
                        if (p + 4 > b.size) return@repeat
                        val l = le32(b, p); p += 4
                        if (l < 0 || p + l > b.size) return@repeat
                        val kv = String(b, p, l, Charsets.UTF_8); p += l
                        val key = kv.substringBefore('=').uppercase()
                        if (key == "LYRICS" || key == "UNSYNCEDLYRICS" || key == "SYNCEDLYRICS") {
                            val v = kv.substringAfter('=')
                            if (lyrics == null || key == "SYNCEDLYRICS") lyrics = v
                        }
                    }
                }
                type == 6 && wantPicture && picture == null -> {   // PICTURE
                    val b = ByteArray(len); input.readFully(b)
                    var p = 4
                    val ml = be32(b, p); p += 4 + ml
                    val dl = be32(b, p); p += 4 + dl + 16
                    val pl = be32(b, p); p += 4
                    if (pl > 0 && p + pl <= b.size) picture = b.copyOfRange(p, p + pl)
                }
                else -> input.skipFully(len.toLong())
            }
        }
        return Result(lyrics = lyrics, picture = picture)
    }

    // ------------------------------------------------------------------ helpers
    private val Byte.u: Int get() = toInt() and 0xff
    private fun ByteArray.startsWith(s: String) = s.indices.all { this[it] == s[it].code.toByte() }
    private fun syncsafe(b: ByteArray, o: Int) = (b[o].u shl 21) or (b[o + 1].u shl 14) or (b[o + 2].u shl 7) or b[o + 3].u
    private fun be32(b: ByteArray, o: Int) = (b[o].u shl 24) or (b[o + 1].u shl 16) or (b[o + 2].u shl 8) or b[o + 3].u
    private fun le32(b: ByteArray, o: Int) = if (o + 4 > b.size) 0 else (b[o + 3].u shl 24) or (b[o + 2].u shl 16) or (b[o + 1].u shl 8) or b[o].u

    private fun unsync(b: ByteArray): ByteArray {
        val out = java.io.ByteArrayOutputStream(b.size)
        var i = 0
        while (i < b.size) {
            out.write(b[i].toInt())
            if (b[i] == 0xFF.toByte() && i + 1 < b.size && b[i + 1] == 0.toByte()) i++
            i++
        }
        return out.toByteArray()
    }

    private fun charset(enc: Int): Charset = when (enc) {
        1 -> Charsets.UTF_16
        2 -> Charsets.UTF_16BE
        3 -> Charsets.UTF_8
        else -> Charsets.ISO_8859_1
    }

    private fun findTerminator(b: ByteArray, from: Int, enc: Int): Int {
        if (enc == 1 || enc == 2) {
            var p = from
            while (p + 1 < b.size) { if (b[p] == 0.toByte() && b[p + 1] == 0.toByte()) return p; p += 2 }
            return b.size
        }
        var p = from
        while (p < b.size && b[p] != 0.toByte()) p++
        return p
    }

    private fun skipString(b: ByteArray, from: Int, enc: Int): Int {
        val end = findTerminator(b, from, enc)
        return end + if (enc == 1 || enc == 2) 2 else 1
    }

    private fun decode(b: ByteArray, from: Int, to: Int, enc: Int): String {
        if (from >= to || from >= b.size) return ""
        return String(b, from, minOf(to, b.size) - from, charset(enc)).trimEnd('\u0000')
    }

    private fun InputStream.readFully(b: ByteArray): Int {
        var n = 0
        while (n < b.size) { val r = read(b, n, b.size - n); if (r <= 0) break; n += r }
        return n
    }

    private fun InputStream.skipFully(n: Long) {
        var left = n
        while (left > 0) { val s = skip(left); if (s <= 0) { if (read() < 0) return; left-- } else left -= s }
    }
}
