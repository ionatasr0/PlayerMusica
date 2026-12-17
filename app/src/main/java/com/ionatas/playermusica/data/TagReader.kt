package com.ionatas.playermusica.data

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.os.ParcelFileDescriptor
import android.util.Base64
import java.io.File
import java.nio.ByteBuffer
import java.nio.channels.FileChannel
import java.io.InputStream
import java.nio.charset.Charset

/**
 * Leitor de tags próprio: letras (ID3v2 USLT/SYLT, comentários Vorbis em FLAC/Ogg/Opus,
 * MP4 ©lyr, APEv2, arquivo .lrc) e capa embutida (ID3v2 APIC, FLAC PICTURE,
 * METADATA_BLOCK_PICTURE, MP4 covr, APEv2 Cover Art).
 */
object TagReader {

    data class Result(val lyrics: String? = null, val synced: List<LyricLine>? = null, val picture: ByteArray? = null)

    fun read(context: Context, track: Track, wantPicture: Boolean): Result {
        val r = runCatching {
            context.contentResolver.openFileDescriptor(track.uri, "r")?.let { pfd ->
                ParcelFileDescriptor.AutoCloseInputStream(pfd).use { input ->
                    val head = ByteArray(12)
                    if (input.readFully(head) < 12) return@use Result()
                    when {
                        head.startsWith("ID3") -> { input.channel.position(4); readId3(input, head.copyOf(4), wantPicture) }
                        head.startsWith("fLaC") -> { input.channel.position(4); readFlac(input, wantPicture) }
                        head.startsWith("OggS") -> readOgg(input.channel, wantPicture)
                        head.copyOfRange(4, 8).startsWith("ftyp") -> readMp4(input.channel, wantPicture)
                        head.startsWith("MAC ") -> readApeTag(input.channel, wantPicture)
                        else -> Result()
                    }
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
                    val (l, pic) = parseVorbisComments(b, 0, wantPicture)
                    if (l != null) lyrics = l
                    if (picture == null) picture = pic
                }
                type == 6 && wantPicture && picture == null -> {   // PICTURE
                    val b = ByteArray(len); input.readFully(b)
                    picture = parseFlacPicture(b)
                }
                else -> input.skipFully(len.toLong())
            }
        }
        return Result(lyrics = lyrics, picture = picture)
    }


    // ------------------------------------------------------------------ comentários Vorbis (FLAC, Ogg Vorbis, Opus)
    /** Devolve (letra, imagem) de um bloco de comentários Vorbis começando em [start]. */
    private fun parseVorbisComments(b: ByteArray, start: Int, wantPicture: Boolean): Pair<String?, ByteArray?> {
        var lyrics: String? = null
        var picture: ByteArray? = null
        var p = start
        val vlen = le32(b, p); if (vlen < 0) return null to null
        p += 4 + vlen
        val n = le32(b, p); p += 4
        for (i in 0 until n) {
            if (p + 4 > b.size) break
            val l = le32(b, p); p += 4
            if (l < 0 || p + l > b.size) break
            val eq = (p until p + l).firstOrNull { b[it] == '='.code.toByte() } ?: run { p += l; null } ?: continue
            val key = String(b, p, eq - p, Charsets.US_ASCII).uppercase()
            when (key) {
                "LYRICS", "UNSYNCEDLYRICS", "SYNCEDLYRICS" -> {
                    val v = String(b, eq + 1, p + l - eq - 1, Charsets.UTF_8)
                    if (lyrics == null || key == "SYNCEDLYRICS") lyrics = v
                }
                "METADATA_BLOCK_PICTURE", "COVERART" -> if (wantPicture && picture == null) {
                    val raw = runCatching { Base64.decode(String(b, eq + 1, p + l - eq - 1, Charsets.US_ASCII), Base64.DEFAULT) }.getOrNull()
                    if (raw != null) picture = if (key == "COVERART") raw else parseFlacPicture(raw)
                }
            }
            p += l
        }
        return lyrics to picture
    }

    private fun parseFlacPicture(b: ByteArray): ByteArray? {
        if (b.size < 32) return null
        var p = 4
        val ml = be32(b, p); if (ml < 0 || ml > b.size) return null
        p += 4 + ml
        val dl = be32(b, p); if (dl < 0 || dl > b.size) return null
        p += 4 + dl + 16
        if (p + 4 > b.size) return null
        val pl = be32(b, p); p += 4
        return if (pl > 0 && p + pl <= b.size) b.copyOfRange(p, p + pl) else null
    }

    // ------------------------------------------------------------------ Ogg (Vorbis / Opus)
    private fun readOgg(ch: FileChannel, wantPicture: Boolean): Result {
        // monta o 2º pacote (comentários) do primeiro fluxo lógico
        val pkt = java.io.ByteArrayOutputStream()
        var pos = 0L
        var packetNo = 0
        var serial = -1
        val limit = 32L shl 20
        while (pos < limit) {
            val h = readAt(ch, pos, 27) ?: break
            if (!h.startsWith("OggS")) break
            val ser = le32(h, 14)
            val nseg = h[26].u
            val lace = readAt(ch, pos + 27, nseg) ?: break
            var bodyPos = pos + 27 + nseg
            val total = lace.sumOf { it.u }
            if (serial == -1) serial = ser
            if (ser == serial) {
                var segStart = bodyPos
                var acc = 0
                for (i in 0 until nseg) {
                    acc += lace[i].u
                    if (lace[i].u < 255) {
                        if (packetNo == 1) {
                            readAt(ch, segStart, acc)?.let { pkt.write(it) }
                            return parseOggComments(pkt.toByteArray(), wantPicture)
                        }
                        packetNo++
                        segStart += acc; acc = 0
                    }
                }
                if (acc > 0 && packetNo == 1) readAt(ch, segStart, acc)?.let { pkt.write(it) }
            }
            pos = bodyPos + total
        }
        return Result()
    }

    private fun parseOggComments(b: ByteArray, wantPicture: Boolean): Result {
        val start = when {
            b.size >= 8 && b.startsWith("OpusTags") -> 8
            b.size >= 7 && b[0] == 3.toByte() && b.copyOfRange(1, 7).startsWith("vorbis") -> 7
            else -> return Result()
        }
        val (l, pic) = parseVorbisComments(b, start, wantPicture)
        return Result(lyrics = l, picture = pic)
    }

    // ------------------------------------------------------------------ MP4 / M4A
    private fun readMp4(ch: FileChannel, wantPicture: Boolean): Result {
        val size = ch.size()
        var pos = 0L
        while (pos + 8 <= size) {
            val h = readAt(ch, pos, 16) ?: break
            var len = be32(h, 0).toLong() and 0xffffffffL
            var hdr = 8
            if (len == 1L) { len = (be32(h, 8).toLong() shl 32) or (be32(h, 12).toLong() and 0xffffffffL); hdr = 16 }
            else if (len == 0L) len = size - pos
            if (len < hdr) break
            if (h.copyOfRange(4, 8).startsWith("moov")) {
                if (len > (64L shl 20)) return Result()
                val moov = readAt(ch, pos + hdr, (len - hdr).toInt()) ?: return Result()
                return parseMoov(moov, wantPicture)
            }
            pos += len
        }
        return Result()
    }

    /** Procura filhos de [type] em b[from, to). */
    private fun findBox(b: ByteArray, from: Int, to: Int, type: String): IntRange? {
        var p = from
        while (p + 8 <= to) {
            val len = be32(b, p)
            if (len < 8 || p + len > to) return null
            if (b.copyOfRange(p + 4, p + 8).startsWith(type)) return (p + 8) until (p + len)
            p += len
        }
        return null
    }

    private fun parseMoov(b: ByteArray, wantPicture: Boolean): Result {
        val udta = findBox(b, 0, b.size, "udta") ?: return Result()
        val meta = findBox(b, udta.first, udta.last + 1, "meta") ?: return Result()
        // 'meta' é FullBox no MP4 (4 bytes de versão/flags), mas não no QuickTime
        val metaStart = if (meta.first + 8 <= b.size && b.copyOfRange(meta.first + 4, meta.first + 8).startsWith("hdlr")) meta.first else meta.first + 4
        val ilst = findBox(b, metaStart, meta.last + 1, "ilst") ?: return Result()
        var lyrics: String? = null
        var picture: ByteArray? = null
        var p = ilst.first
        val end = ilst.last + 1
        while (p + 8 <= end) {
            val len = be32(b, p)
            if (len < 8 || p + len > end) break
            val isLyr = b[p + 4] == 0xA9.toByte() && b.copyOfRange(p + 5, p + 8).startsWith("lyr")
            val isCovr = b.copyOfRange(p + 4, p + 8).startsWith("covr")
            if (isLyr || (isCovr && wantPicture)) {
                val data = findBox(b, p + 8, p + len, "data")
                if (data != null && data.last + 1 - data.first >= 8) {
                    val from = data.first + 8
                    val to = data.last + 1
                    if (isLyr && lyrics == null) lyrics = String(b, from, to - from, Charsets.UTF_8)
                    if (isCovr && picture == null && to > from) picture = b.copyOfRange(from, to)
                }
            }
            p += len
        }
        return Result(lyrics = lyrics, picture = picture)
    }

    // ------------------------------------------------------------------ APEv2 (Monkey's Audio)
    private fun readApeTag(ch: FileChannel, wantPicture: Boolean): Result {
        val size = ch.size()
        for (footerPos in listOf(size - 32, size - 128 - 32)) {
            if (footerPos < 0) continue
            val f = readAt(ch, footerPos, 32) ?: continue
            if (!f.startsWith("APETAGEX")) continue
            val tagSize = le32(f, 12).toLong() and 0xffffffffL
            val count = le32(f, 16)
            if (tagSize < 32 || tagSize > minOf(footerPos + 32, 64L shl 20)) return Result()
            val b = readAt(ch, footerPos + 32 - tagSize, (tagSize - 32).toInt()) ?: return Result()
            var lyrics: String? = null
            var picture: ByteArray? = null
            var p = 0
            for (i in 0 until count) {
                if (p + 8 > b.size) break
                val vlen = le32(b, p)
                var k = p + 8
                while (k < b.size && b[k] != 0.toByte()) k++
                if (vlen < 0 || k + 1 + vlen > b.size) break
                val key = String(b, p + 8, k - p - 8, Charsets.US_ASCII).uppercase()
                val v = k + 1
                when {
                    key == "LYRICS" && lyrics == null -> lyrics = String(b, v, vlen, Charsets.UTF_8)
                    key == "COVER ART (FRONT)" && wantPicture && picture == null -> {
                        var z = v
                        while (z < v + vlen && b[z] != 0.toByte()) z++   // nome do arquivo antes da imagem
                        if (z + 1 < v + vlen) picture = b.copyOfRange(z + 1, v + vlen)
                    }
                }
                p = v + vlen
            }
            return Result(lyrics = lyrics, picture = picture)
        }
        return Result()
    }

    private fun readAt(ch: FileChannel, pos: Long, n: Int): ByteArray? {
        if (n < 0 || pos < 0) return null
        val buf = ByteBuffer.allocate(n)
        var at = pos
        while (buf.hasRemaining()) {
            val r = ch.read(buf, at)
            if (r <= 0) return null
            at += r
        }
        return buf.array()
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
