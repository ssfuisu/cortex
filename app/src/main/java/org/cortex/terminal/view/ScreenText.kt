package org.cortex.terminal.view

import org.cortex.terminal.emulator.TerminalRow
import java.text.BreakIterator

/**
 * The rows on the screen as one text, the way a screen reader gets it, with the place of the cursor in
 * it (#122). A line the terminal wrapped is one line of the text, and the rows with nothing on them are
 * left out. Each character knows its cell, so a place in the text can be found on the screen again.
 */
internal class ScreenText private constructor(
    val text: String,
    /** Where the cursor is in [text]: before the character it is on. Its end when it is not on the screen. */
    val cursor: Int,
    private val rowOf: IntArray,
    private val colOf: IntArray
) {
    /** The row on the screen of the character at [offset] (or of the end of the text). */
    fun row(offset: Int): Int = rowOf[offset]

    /** The first cell of the character at [offset]; for a line break, the cell after the line's last one. */
    fun col(offset: Int): Int = colOf[offset]

    /**
     * The characters in the cells from [col1] of [row1] to [col2] of [row2] (that one too), as the first
     * of them and the place after the last. The same place twice when there are none.
     */
    fun range(row1: Int, col1: Int, row2: Int, col2: Int): Pair<Int, Int> {
        var from = -1
        var to = -1
        for (i in text.indices) {
            if (text[i] == '\n') continue
            if (from < 0 && (rowOf[i] > row1 || (rowOf[i] == row1 && colOf[i] >= col1))) from = i
            if (rowOf[i] < row2 || (rowOf[i] == row2 && colOf[i] <= col2)) to = i + 1
        }
        if (from < 0) from = text.length
        return from to maxOf(from, to)
    }

    fun lineStart(offset: Int): Int = if (offset <= 0) 0 else text.lastIndexOf('\n', offset - 1) + 1

    fun lineEnd(offset: Int): Int = text.indexOf('\n', offset).let { if (it < 0) text.length else it }

    /** Whether [offset] is in the line the cursor is in: the command line, at a prompt. */
    fun isOnCursorLine(offset: Int): Boolean = offset in lineStart(cursor)..lineEnd(cursor)

    /** How many times an arrow key goes from one place of a line to the other: once for each character. */
    fun charactersBetween(from: Int, to: Int): Int = text.codePointCount(minOf(from, to), maxOf(from, to))

    /**
     * The next piece of the text from [offset] on, as an Android text field moves through its text for a
     * screen reader, or the one before it; null when there is none. The start and the end.
     */
    fun segment(offset: Int, unit: TextUnit, forward: Boolean): Pair<Int, Int>? = when (unit) {
        TextUnit.CHARACTER -> {
            val chars = BreakIterator.getCharacterInstance()
            chars.setText(text)
            if (forward) {
                if (offset >= text.length) null else offset to chars.following(offset)
            } else {
                if (offset <= 0) null else chars.preceding(offset) to offset
            }
        }
        TextUnit.WORD -> {
            val isWord = { i: Int -> !text[i].isWhitespace() }
            if (forward) {
                var from = offset
                while (from < text.length && !isWord(from)) from++
                var to = from
                while (to < text.length && isWord(to)) to++
                if (to == from) null else from to to
            } else {
                var to = offset
                while (to > 0 && !isWord(to - 1)) to--
                var from = to
                while (from > 0 && isWord(from - 1)) from--
                if (to == from) null else from to to
            }
        }
        TextUnit.LINE -> if (forward) {
            val from = if (offset < text.length && text[offset] == '\n') offset + 1 else offset
            if (from >= text.length) null else from to lineEnd(from)
        } else {
            val to = if (offset > 0 && text[offset - 1] == '\n') offset - 1 else offset
            if (offset <= 0) null else lineStart(to) to to
        }
        TextUnit.PAGE -> if (text.isEmpty() || offset == (if (forward) text.length else 0)) null else 0 to text.length
    }

    enum class TextUnit { CHARACTER, WORD, LINE, PAGE }

    companion object {
        val EMPTY = ScreenText("", 0, intArrayOf(0), intArrayOf(0))

        /**
         * The text of [rows] rows, which [rowAt] gives. [cursorRow] is -1 when the cursor is not on them
         * (the scrollback is shown); [cursorCol] is the number of columns when the next character wraps.
         */
        fun of(rows: Int, cursorRow: Int, cursorCol: Int, rowAt: (Int) -> TerminalRow): ScreenText {
            val sb = StringBuilder()
            var rowOf = IntArray(256)
            var colOf = IntArray(256)
            fun cell(row: Int, col: Int) {
                if (sb.length >= rowOf.size) {
                    rowOf = rowOf.copyOf(rowOf.size * 2)
                    colOf = colOf.copyOf(colOf.size * 2)
                }
                rowOf[sb.length] = row
                colOf[sb.length] = col
            }
            var cursor = -1
            var lastRow = -1 // the row before this one in the text, and how many of its cells are in it
            var lastEnd = 0
            var joined = false
            for (r in 0 until rows) {
                val row = rowAt(r)
                val here = r == cursorRow
                val at = if (!here) 0 else if (row.isTail(cursorCol)) cursorCol - 1 else cursorCol.coerceIn(0, row.cols)
                val wraps = row.isWrapped && r + 1 < rows
                var n = row.cols
                if (wraps) {
                    // The cell a wide character did not fit into is not a space of the line
                    if (n > 0 && row.chars[n - 1] == ' ' && rowAt(r + 1).isWideHead(0)) n--
                } else {
                    while (n > 0 && row.chars[n - 1] == ' ') n--
                    if (here) n = maxOf(n, at) // the spaces typed before the cursor are there
                }
                if (n == 0 && !here && !joined) continue
                if (lastRow >= 0 && !joined) {
                    cell(lastRow, lastEnd)
                    sb.append('\n')
                }
                for (c in 0 until n) {
                    val ch = row.chars[c]
                    if (ch == TerminalRow.WIDE_TAIL) continue
                    if (here && cursor < 0 && c >= at) cursor = sb.length
                    cell(r, c)
                    if (ch == TerminalRow.ASTRAL) {
                        val pair = Character.toChars(row.astralAt(c))
                        sb.append(pair[0])
                        if (pair.size > 1) {
                            cell(r, c)
                            sb.append(pair[1])
                        }
                    } else {
                        sb.append(ch)
                    }
                }
                if (here && cursor < 0) cursor = sb.length
                lastRow = r
                lastEnd = n
                joined = wraps
            }
            cell(maxOf(lastRow, 0), lastEnd)
            return ScreenText(sb.toString(), if (cursor < 0) sb.length else cursor, rowOf.copyOf(sb.length + 1), colOf.copyOf(sb.length + 1))
        }
    }
}
