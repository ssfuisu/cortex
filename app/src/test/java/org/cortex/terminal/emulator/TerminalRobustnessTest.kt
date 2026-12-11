package org.cortex.terminal.emulator

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** Sequences that once killed the session, froze the app or left the screen wrong. */
class TerminalRobustnessTest {

    private val esc = "\u001b"

    private fun TerminalEmulator.feed(text: String) {
        val bytes = text.toByteArray(Charsets.UTF_8)
        processInput(bytes, 0, bytes.size)
    }

    private fun TerminalEmulator.row(r: Int) = buffer.screen[r].getText()

    @Test
    fun hugeParametersKeepTheCursorOnTheScreen() {
        val e = TerminalEmulator(rows = 5, cols = 20)
        e.feed("$esc[2147483647B$esc[J")
        assertEquals(4, e.buffer.cursorRow)
        e.feed("$esc[99999999999999999999C")
        assertEquals(19, e.buffer.cursorCol)
        e.feed("$esc[2147483647;2147483647H")
        assertEquals(4, e.buffer.cursorRow)
        assertEquals(19, e.buffer.cursorCol)
        e.feed("${esc}[1;1Hok")
        assertEquals("ok", e.row(0))
    }

    @Test
    fun hugeCountsOfLinesScrollsAndTabsAreQuick() {
        val e = TerminalEmulator(rows = 5, cols = 20)
        e.feed("a\r\nb\r\nc")
        val start = System.nanoTime()
        e.feed("$esc[999999999S$esc[999999999T$esc[1;1H$esc[999999999L$esc[999999999M$esc[999999999I$esc[999999999Z")
        assertTrue("took too long", System.nanoTime() - start < 2_000_000_000L)
        for (r in 0 until 5) assertEquals("", e.row(r))
    }

    @Test
    fun aLongListOfParametersIsCut() {
        val e = TerminalEmulator(rows = 5, cols = 20)
        e.feed("$esc[" + ";".repeat(200_000) + "mx")
        assertEquals("x", e.row(0))
    }

    @Test
    fun insertAndDeleteLineOutsideTheScrollRegionDoNothing() {
        val e = TerminalEmulator(rows = 5, cols = 20)
        e.feed("1\r\n2\r\n3\r\n4\r\n5")
        e.feed("$esc[2;3r$esc[5;1H$esc[L")
        assertEquals("1", e.row(0))
        assertEquals("5", e.row(4))
    }

    @Test
    fun aLongOscEndedByStIsOverAndTheTextAfterItShows() {
        val e = TerminalEmulator(rows = 5, cols = 20)
        e.feed("$esc]52;c;" + "A".repeat(TerminalEmulator.MAX_OSC52_CHARS + 10) + "$esc\\after")
        assertEquals("after", e.row(0))
        e.feed("\r\n$esc]0;" + "t".repeat(TerminalEmulator.MAX_OSC_CHARS * 2) + "$esc\\again")
        assertEquals("again", e.row(1))
    }

    @Test
    fun anEscInsideAnOscStartsTheNextSequence() {
        val e = TerminalEmulator(rows = 5, cols = 20)
        var title = ""
        e.onTitleChange = { title = it }
        e.feed("$esc]0;cut${esc}[2;1Hx")
        assertEquals("cut", title)
        assertEquals("x", e.row(1))
    }

    @Test
    fun decLineDrawingShowsBoxCharacters() {
        val e = TerminalEmulator(rows = 5, cols = 20)
        e.feed("$esc(0lqqk$esc(B ok")
        assertEquals("┌──┐ ok", e.row(0))
        // SO / SI switch to G1 and back
        e.feed("\r\n$esc)0a\u000ex\u000fx")
        assertEquals("a│x", e.row(1))
    }

    @Test
    fun resetPutsTheTerminalBackAsNew() {
        val e = TerminalEmulator(rows = 5, cols = 20)
        e.feed("$esc[?1049h$esc[2;3r$esc[?25l$esc[1;7m$esc(0")
        e.feed("${esc}c")
        assertFalse(e.buffer.isAlternate)
        assertTrue(e.buffer.isCursorVisible)
        assertEquals(0, e.buffer.scrollTop)
        assertEquals(4, e.buffer.scrollBottom)
        assertEquals(0.toByte(), e.buffer.currentStyle)
        e.feed("q")
        assertEquals("q", e.row(0))
    }

    @Test
    fun softResetKeepsTheScreen() {
        val e = TerminalEmulator(rows = 5, cols = 20)
        e.feed("text$esc[2;3r$esc[?25l$esc[1m$esc[!p")
        assertTrue(e.buffer.isCursorVisible)
        assertEquals(0, e.buffer.scrollTop)
        assertEquals(4, e.buffer.scrollBottom)
        assertEquals(0.toByte(), e.buffer.currentStyle)
        assertEquals("text", e.row(0))
    }

    @Test
    fun theUnderlineColorDoesNotChangeTheText() {
        val e = TerminalEmulator(rows = 5, cols = 20)
        e.feed("$esc[58;2;10;20;30m$esc[58;5;200m$esc[59mx")
        assertEquals(0.toByte(), e.buffer.currentStyle)
        assertEquals(TerminalColor.DEFAULT_FG, e.buffer.currentFg)
        assertEquals(TerminalColor.DEFAULT_BG, e.buffer.currentBg)
    }

    @Test
    fun colonSubParametersBelongToTheirCode() {
        val e = TerminalEmulator(rows = 5, cols = 20)
        e.feed("$esc[4m")
        assertEquals(2.toByte(), e.buffer.currentStyle)
        e.feed("$esc[4:0m")
        assertEquals(0.toByte(), e.buffer.currentStyle)
        e.feed("$esc[4:3m")
        assertEquals(2.toByte(), e.buffer.currentStyle)
        // "38:5:1" is a color, the 1 after it is not bold
        e.feed("$esc[0m$esc[38:5:1m")
        assertEquals(0.toByte(), e.buffer.currentStyle)
        assertEquals(TerminalColor.COLOR_PALETTE[1], e.buffer.currentFg)
        // the 4 of "38:2::1:4:7" is not underline
        e.feed("$esc[0m$esc[38:2::1:4:7m")
        assertEquals(0.toByte(), e.buffer.currentStyle)
    }

    @Test
    fun legacyMouseReportsFarColumnsAsBytes() {
        val e = TerminalEmulator(rows = 5, cols = 300)
        val near = e.getMouseClickSequence(0, 10, 2)
        assertArrayEquals(byteArrayOf(27, '['.code.toByte(), 'M'.code.toByte(), 32, 42, 34), near.copyOf(6))
        val far = e.getMouseClickSequence(0, 120, 2)
        assertEquals(12, far.size)
        assertEquals((32 + 120).toByte(), far[4])
        val beyond = e.getMouseScrollSequence(true, 290, 2)
        assertEquals(255.toByte(), beyond[4])
        e.isMouseUtf8 = true
        val utf8 = e.getMouseScrollSequence(true, 120, 2)
        assertEquals(String(utf8, Charsets.UTF_8), "$esc[M" + (32 + 64).toChar() + (32 + 120).toChar() + (32 + 2).toChar())
    }

    @Test
    fun saveAndRestoreCursorKeepTheLineDrawingSet() {
        val e = TerminalEmulator(rows = 5, cols = 20)
        e.feed("$esc(0${esc}7$esc(B${esc}8q")
        assertEquals("─", e.row(0))
    }

    @Test
    fun copyingAfterAWidthChangeOnTheAlternateScreenReadsOnlyWhatARowHas() {
        val e = TerminalEmulator(rows = 4, cols = 10)
        e.feed("0123456789\r\nabc\r\nd\r\ne\r\nf")
        e.feed("$esc[?1049h")
        e.resize(4, 30)
        val text = e.buffer.getSelectedText(-1, 0, 0, 29)
        assertTrue(text, text.startsWith("0123456789"))
    }

    @Test
    fun theKeyboardOverAFullScreenProgramKeepsTheMainScreen() {
        val e = TerminalEmulator(rows = 6, cols = 10)
        e.feed("l1\r\nl2\r\nl3\r\nl4\r\nl5\r\nl6")
        e.feed("$esc[?1049h")
        e.resize(3, 10)
        e.feed("$esc[?1049l")
        // The lines that no longer fit went to the scrollback, the cursor's line is still on screen
        assertEquals("l6", e.row(e.buffer.cursorRow))
        val all = e.buffer.history.map { it.getText() } + e.buffer.screen.map { it.getText() }
        assertEquals(listOf("l1", "l2", "l3", "l4", "l5", "l6"), all.filter { it.isNotEmpty() })
        e.resize(6, 10)
        assertEquals(listOf("l1", "l2", "l3", "l4", "l5", "l6"), e.buffer.screen.map { it.getText() })
    }

    @Test
    fun rewrappingDoesNotCutAWideCharacterInTwo() {
        val e = TerminalEmulator(rows = 5, cols = 6)
        e.feed("ab\u4e2d\u6587cd")
        e.resize(5, 3)
        // a b | 中 | 文 c? : the wide character that would start in the last column moves down
        val rows = e.buffer.screen.map { it.getText() }
        assertEquals("ab", rows[0])
        assertEquals("\u4e2dc".substring(0, 1), rows[1].substring(0, 1))
        val joined = e.buffer.transcript(10)
        assertEquals("ab\u4e2d\u6587cd", joined)
        e.resize(5, 8)
        assertEquals("ab\u4e2d\u6587cd", e.row(0))
    }

    @Test
    fun searchMarksMoveWithInsertedAndDeletedCharacters() {
        val row = TerminalRow(10)
        "abcdef".forEachIndexed { i, ch -> row.setChar(i, ch, 0, 0) }
        row.isSearchMatch[3] = true
        row.isUrlLink[3] = true
        row.insertChars(0, 2)
        assertTrue(row.isSearchMatch[5])
        assertFalse(row.isSearchMatch[3])
        assertTrue(row.isUrlLink[5])
        row.deleteChars(0, 4)
        assertTrue(row.isSearchMatch[1])
        assertFalse(row.isSearchMatch[5])
        assertEquals('d', row.chars[1])
    }
}
