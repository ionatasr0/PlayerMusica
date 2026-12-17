package com.ionatas.playermusica.data

data class LyricLine(val timeMs: Long, val text: String)

/** Letra pronta para exibir: sincronizada (linhas com tempo) ou texto simples. */
data class Lyrics(val lines: List<LyricLine>, val synced: Boolean) {
    /** Índice da linha ativa em `positionMs` (−1 antes da primeira). */
    fun indexAt(positionMs: Long): Int {
        if (!synced || lines.isEmpty()) return -1
        var lo = 0
        var hi = lines.size - 1
        var ans = -1
        while (lo <= hi) {
            val mid = (lo + hi) / 2
            if (lines[mid].timeMs <= positionMs) { ans = mid; lo = mid + 1 } else hi = mid - 1
        }
        return ans
    }

    companion object {
        private val TIME = Regex("""\[(\d{1,3}):(\d{1,2})(?:[.:](\d{1,3}))?]""")
        private val OFFSET = Regex("""\[offset:\s*([+-]?\d+)\s*]""", RegexOption.IGNORE_CASE)

        /** Interpreta texto LRC; se não houver marcações de tempo, vira letra simples. */
        fun parse(text: String): Lyrics? {
            if (text.isBlank()) return null
            val offset = OFFSET.find(text)?.groupValues?.get(1)?.toLongOrNull() ?: 0L
            val out = ArrayList<LyricLine>()
            for (raw in text.lineSequence()) {
                val matches = TIME.findAll(raw).toList()
                if (matches.isEmpty()) continue
                val content = raw.substring(matches.last().range.last + 1).trim()
                    .replace(Regex("""<\d{1,3}:\d{1,2}(?:[.:]\d{1,3})?>"""), "")   // tempos por palavra (LRC estendido)
                for (m in matches) {
                    val min = m.groupValues[1].toLong()
                    val sec = m.groupValues[2].toLong()
                    val fracStr = m.groupValues[3]
                    val frac = when (fracStr.length) { 0 -> 0L; 1 -> fracStr.toLong() * 100; 2 -> fracStr.toLong() * 10; else -> fracStr.toLong() }
                    out += LyricLine((min * 60_000 + sec * 1000 + frac - offset).coerceAtLeast(0), content)
                }
            }
            if (out.isNotEmpty()) {
                out.sortBy { it.timeMs }
                return Lyrics(out, synced = true)
            }
            val lines = text.lines().map { LyricLine(0, it.trim()) }
            return Lyrics(lines, synced = false)
        }
    }
}
