package org.cortex.terminal.emulator

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Test
import java.util.Random
import java.util.zip.CRC32

/**
 * Scrolling moves row objects instead of copying their contents (and reuses the oldest history row
 * once the scrollback is full). Nothing a user can see may change because of that, so this feeds
 * reproducible pseudo-random output through the emulator (text, colours, scroll regions, insert and
 * delete line, alternate screen, resizes, hyperlinks, odd chunking) and compares a checksum of the
 * complete state with the checksums the copying implementation produced.
 */
class TerminalScrollEquivalenceTest {

    private val esc = "\u001b"

    /** A reproducible stream of terminal output and resize requests; one entry per step. */
    private fun run(seed: Long): Long {
        val rnd = Random(seed)
        var rows = 5 + rnd.nextInt(8)
        var cols = 10 + rnd.nextInt(21)
        val emu = TerminalEmulator(rows = rows, cols = cols)
        // The recorded states come from before width changes rewrapped the lines.
        emu.buffer.reflowOnResize = false
        // ... and before the Japanese word below took two cells for each character
        emu.buffer.wideCharacters = false
        val words = listOf("alpha", "beta", "gamma", "Türkçe", "şğüöçı", "日本", "x", "cortex", "  ", "0123456789", "~", "ünï")

        fun feed(text: String) {
            val bytes = text.toByteArray(Charsets.UTF_8)
            var p = 0
            while (p < bytes.size) { // split at arbitrary points, also inside multi-byte characters
                val n = minOf(1 + rnd.nextInt(24), bytes.size - p)
                emu.processInput(bytes, p, n)
                p += n
            }
        }

        repeat(700) {
            when (rnd.nextInt(25)) {
                0, 1, 2, 3, 4 -> {
                    val sb = StringBuilder()
                    repeat(1 + rnd.nextInt(8)) { sb.append(words[rnd.nextInt(words.size)]).append(' ') }
                    feed(sb.toString())
                }
                5, 6, 7 -> feed("\r\n".repeat(1 + rnd.nextInt(4)))
                8 -> feed("$esc[${listOf("0", "1", "4", "7", "1;4", "22", "24", "27").random(rnd)}m")
                // colours are set directly: the palette behind SGR colours comes from android.graphics.Color,
                // which the unit-test android.jar answers with 0
                22 -> {
                    emu.buffer.currentFg = if (rnd.nextInt(4) == 0) TerminalColor.DEFAULT_FG else 0x100000 + rnd.nextInt(6)
                    emu.buffer.currentBg = if (rnd.nextInt(4) == 0) TerminalColor.DEFAULT_BG else 0x200000 + rnd.nextInt(6)
                }
                9 -> feed("$esc[${1 + rnd.nextInt(3)}${listOf("L", "M", "S", "T").random(rnd)}")
                10 -> {
                    val top = 1 + rnd.nextInt(rows)
                    val bottom = top + rnd.nextInt(rows - top + 1)
                    feed("$esc[$top;${bottom}r")
                }
                11 -> feed("$esc[r")
                12 -> feed("$esc[${1 + rnd.nextInt(rows)};${1 + rnd.nextInt(cols)}H")
                13 -> feed("$esc[${1 + rnd.nextInt(4)}${listOf("A", "B", "C", "D").random(rnd)}")
                14 -> feed("$esc[${rnd.nextInt(3)}${listOf("J", "K").random(rnd)}")
                15 -> feed(listOf("${esc}M", "${esc}D", "${esc}E").random(rnd))
                16 -> feed(if (rnd.nextBoolean()) "$esc[?1049h" else "$esc[?1049l")
                17 -> {
                    rows = 4 + rnd.nextInt(11)
                    cols = 8 + rnd.nextInt(23)
                    emu.resize(rows, cols)
                }
                18 -> feed("$esc]8;;https://example.com/${rnd.nextInt(100)}$esc\\link$esc]8;;$esc\\")
                19 -> feed("${esc}[2J${esc}[H")
                20 -> feed("\r${esc}[2K${words[rnd.nextInt(words.size)]}")
                // a long burst of output, so that the 5000-line scrollback fills up and its oldest rows get reused
                21 -> repeat(100 + rnd.nextInt(300)) { feed("burst ${rnd.nextInt(1000)} ${words[rnd.nextInt(words.size)]}\r\n") }
                else -> feed("\r\n" + words[rnd.nextInt(words.size)].repeat(1 + rnd.nextInt(6)))
            }
        }
        return digest(emu)
    }

    private fun <T> List<T>.random(rnd: Random): T = this[rnd.nextInt(size)]

    private fun normFg(c: Int) = if (c == TerminalColor.DEFAULT_FG) -1 else c
    private fun normBg(c: Int) = if (c == TerminalColor.DEFAULT_BG) -2 else c

    private fun digest(emu: TerminalEmulator): Long {
        val crc = CRC32()
        fun put(v: Int) {
            crc.update(v and 0xff); crc.update((v shr 8) and 0xff); crc.update((v shr 16) and 0xff); crc.update((v shr 24) and 0xff)
        }
        fun row(r: TerminalRow) {
            put(r.cols)
            for (c in 0 until r.cols) {
                put(r.chars[c].code); put(normFg(r.fgColors[c])); put(normBg(r.bgColors[c])); put(r.styles[c].toInt())
                put(if (r.isSearchMatch[c]) 1 else 0); put(if (r.isUrlLink[c]) 1 else 0)
                put(r.linkAt(c)?.hashCode() ?: 0)
            }
            put(if (r.isWrapped) 1 else 0)
        }
        val b = emu.buffer
        put(b.rows); put(b.cols); put(b.cursorRow); put(b.cursorCol); put(b.scrollTop); put(b.scrollBottom)
        put(if (b.isAlternate) 1 else 0); put(if (b.isWrapPending) 1 else 0)
        put(b.history.size)
        for (r in b.history) row(r)
        for (r in b.screen) row(r)
        return crc.value
    }

    @Test
    fun scrollingGivesTheSameStateAsCopyingRows() {
        // Produced by the implementation that copied rows (v1.26.29) for seeds 1..40, recorded again in
        // 1.30.3 with the scrolling code unchanged: insert / delete line became limited to the scroll region
        // (and move the cursor to the first column), and a height change on the alternate screen keeps the
        // lines of the main screen under it. With those two put back as they were, the old checksums match.
        val expected = longArrayOf(
            559905210L, 2546137769L, 1716708733L, 2579408248L, 1529349756L,
            625220503L, 1632062635L, 2810106525L, 3636949089L, 1696867103L,
            2777826832L, 2342691312L, 4133476166L, 3630123367L, 3717312630L,
            3969213767L, 3300143564L, 1621476442L, 4000551726L, 3327136266L,
            2672367882L, 605541589L, 3791609143L, 2927320839L, 1307192716L,
            22829709L, 1302371061L, 34726883L, 2830418303L, 1387399029L,
            611170574L, 3146266208L, 3543578819L, 42679495L, 2217727390L,
            1960475918L, 2927304404L, 2474216279L, 668612712L, 2461968604L,
        )
        val actual = LongArray(expected.size) { run(it + 1L) }
        for (i in expected.indices) {
            assertEquals("seed ${i + 1}: state after the stream differs from the copying implementation", expected[i], actual[i])
        }
        assertEquals("every seed must give a different state, or the streams test nothing", expected.size, actual.toSet().size)
    }

    @Test
    fun theScrollbackFillsUpAndKeepsItsLimit() {
        // guards the test above: its streams must reach the point where the oldest history row is reused
        val rnd = Random(3)
        val emu = TerminalEmulator(rows = 8, cols = 20)
        val text = StringBuilder()
        repeat(6000) { text.append("line ").append(rnd.nextInt(1000)).append("\r\n") }
        val bytes = text.toString().toByteArray()
        emu.processInput(bytes, 0, bytes.size)
        assertEquals(5000, emu.buffer.history.size)
    }

    @Test
    fun theStreamsAreReproducible() {
        assertEquals(run(7), run(7))
        assertNotEquals(run(7), run(8))
    }

    /** Used once, against the old implementation, to produce the expected values above. */
    fun printGolden() {
        println((1..40).joinToString(", ") { "${run(it.toLong())}L" })
    }
}
