package org.cortex.terminal.emulator

import android.graphics.Color
import java.nio.ByteBuffer
import java.nio.CharBuffer
import java.nio.charset.CharsetDecoder
import java.nio.charset.CodingErrorAction
import java.nio.charset.StandardCharsets
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

class TerminalEmulator(
    rows: Int,
    cols: Int,
    var onScreenUpdate: (() -> Unit)? = null
) {
    val lock = ReentrantLock()
    val buffer = TerminalBuffer(rows, cols)

    private val utf8Decoder: CharsetDecoder = StandardCharsets.UTF_8.newDecoder()
        .onMalformedInput(CodingErrorAction.REPLACE)
        .onUnmappableCharacter(CodingErrorAction.REPLACE)
    private var charBuffer: CharBuffer = CharBuffer.allocate(4096)

    private enum class State {
        NORMAL, ESCAPE, CSI, OSC, CHARSET, STRING_IGNORE
    }

    private var state = State.NORMAL
    private val csiParams = ArrayList<Int>()
    // Whether the parameter at the same index came after a colon: a sub-parameter of the one before
    private val csiSub = ArrayList<Boolean>()
    private var csiNextSub = false
    private var csiCurrentParam = 0
    private var csiHasParam = false
    private var csiPrefix: Char? = null
    private var csiIntermediate: Char? = null
    private val oscBuffer = StringBuilder()
    // The OSC string had an ESC as its last character: a backslash after it ends the string (ST)
    private var oscEscaped = false

    // Character sets: G0 and G1, and which of them is in use (SO picks G1, SI G0). Only the DEC
    // Special Graphics set ('0') differs from ASCII: the line drawing of ncurses, dialog and whiptail.
    private var g0Graphics = false
    private var g1Graphics = false
    private var useG1 = false
    private var charsetTarget = 0
    private val graphicsActive: Boolean
        get() = if (useG1) g1Graphics else g0Graphics

    internal companion object {
        const val MAX_OSC_CHARS = 8192
        // base64 of 256 KiB; larger clipboard payloads are dropped instead of truncated.
        const val MAX_OSC52_CHARS = 350_000
        const val MAX_OSC52_BYTES = 256 * 1024
        const val MAX_LINK_CHARS = 2048
        // A CSI parameter larger than this is taken as this (no move or count is ever that large), and
        // a sequence keeps only its first parameters (xterm keeps 30): the rest are dropped.
        const val MAX_CSI_PARAM = 65535
        const val MAX_CSI_PARAMS = 32

        /** The DEC Special Graphics characters for '_' (0x5f) to '~' (0x7e), as xterm draws them. */
        private const val DEC_GRAPHICS =
            "\u00a0\u25c6\u2592\u2409\u240c\u240d\u240a\u00b0\u00b1\u2424\u240b\u2518\u2510\u250c\u2514\u253c" +
                "\u23ba\u23bb\u2500\u23bc\u23bd\u251c\u2524\u2534\u252c\u2502\u2264\u2265\u03c0\u2260\u00a3\u00b7"

        /** What [c] shows as in the DEC Special Graphics set. */
        internal fun decGraphics(c: Char): Char =
            if (c in '_'..'~') DEC_GRAPHICS[c - '_'] else c
        // Longest a program can hold the previous frame on screen with mode 2026 (a program that
        // crashes in the middle of a frame must not freeze the display).
        const val SYNC_UPDATE_TIMEOUT_MS = 150L
    }

    var onTitleChange: ((String) -> Unit)? = null
    var onBell: (() -> Unit)? = null

    /** OSC 52: a program asked to put [String] on the clipboard. Called with the emulator lock held. */
    var onClipboardSet: ((String) -> Unit)? = null

    internal var monotonicMs: () -> Long = { System.nanoTime() / 1_000_000L }
    private var oscOverflow = false
    var onSendResponse: ((String) -> Unit)? = null
    var isApplicationCursorKeys = false

    enum class MouseMode {
        OFF,
        X10,          // 9
        VT200,        // 1000, 1001
        CELL_MOTION,  // 1002
        ALL_MOTION    // 1003
    }

    var mouseMode = MouseMode.OFF
    var isMouseSgr = false      // 1006
    var isMouseUrxvt = false    // 1015
    var isMouseUtf8 = false     // 1005

    val isMouseTrackingActive: Boolean
        get() = mouseMode != MouseMode.OFF

    /** Mode 2004: pastes are wrapped in ESC [200~ ... ESC [201~, see [bracketedPaste]. */
    @Volatile
    var isBracketedPasteMode = false
        private set

    /** Mode 1004: the program wants ESC [I / ESC [O when the terminal gains or loses focus, see [focusReport]. */
    @Volatile
    var isFocusReportingMode = false
        private set

    enum class CursorShape { BLOCK, UNDERLINE, BAR }

    /** DECSCUSR (CSI Ps SP q). Ps 0 restores Cortex's own cursor, a steady block. */
    @Volatile
    var cursorShape = CursorShape.BLOCK
        private set

    @Volatile
    var isCursorBlinking = false
        private set

    // Mode 2026 (synchronized output): when the program started its current frame, or -1 outside of one.
    @Volatile
    private var syncUpdateSinceMs = -1L
    // Whether a frame ended during the latest processInput(); that frame is complete and can be drawn.
    @Volatile
    private var syncFrameEnded = false

    /**
     * How long the view should keep showing the previous frame because the program is still drawing the
     * next one (mode 2026), or 0 when the screen can be drawn now. A frame that is never ended holds the
     * screen for [SYNC_UPDATE_TIMEOUT_MS] at most.
     */
    fun synchronizedUpdateRemainingMs(): Long {
        val since = syncUpdateSinceMs
        if (since < 0L || syncFrameEnded) return 0L
        return (SYNC_UPDATE_TIMEOUT_MS - (monotonicMs() - since)).coerceAtLeast(0L)
    }

    /** What to send when the terminal gains or loses focus: ESC [I / ESC [O in mode 1004, else null. */
    fun focusReport(focused: Boolean): String? {
        if (!isFocusReportingMode) return null
        return if (focused) "\u001b[I" else "\u001b[O"
    }

    /**
     * What a paste of [text] sends in bracketed paste mode (2004), or null when the program did not ask
     * for it. The text keeps its line breaks (as CR, like the Enter key), wrapped in ESC [200~ ... ESC [201~
     * so the program knows it was pasted: a shell lets you edit the lines instead of running them, an
     * editor does not auto-indent them. Control characters other than tab are removed, so the text cannot
     * end the bracket early ("ESC [201~") and then type commands; trailing line breaks are dropped, as in
     * an unbracketed paste. Returns "" when nothing is left to paste.
     */
    fun bracketedPaste(text: String): String? {
        if (!isBracketedPasteMode) return null
        val clean = StringBuilder(text.length)
        var i = 0
        while (i < text.length) {
            val c = text[i]
            when {
                c == '\r' || c == '\n' -> {
                    clean.append('\r')
                    if (c == '\r' && i + 1 < text.length && text[i + 1] == '\n') i++
                }
                c == '\t' -> clean.append(c)
                c < ' ' || c.code in 0x7f..0x9f -> {}
                else -> clean.append(c)
            }
            i++
        }
        val body = clean.trimEnd('\r')
        if (body.isEmpty()) return ""
        return "\u001b[200~$body\u001b[201~"
    }

    /**
     * The bytes of a mouse report in the legacy encoding (ESC [ M and three bytes of 32 + value). Each value
     * is one byte, so up to 223 can be told: a column past that is told as the last one. In mode 1005 the
     * values are characters in UTF-8 instead, which reach 2015.
     */
    private fun legacyMouse(sb: java.io.ByteArrayOutputStream, button: Int, col: Int, row: Int) {
        sb.write(0x1b)
        sb.write('['.code)
        sb.write('M'.code)
        for (v in intArrayOf(button, col, row)) {
            if (isMouseUtf8) {
                val ch = (32 + v.coerceIn(0, 2015)).toChar()
                sb.write(ch.toString().toByteArray(StandardCharsets.UTF_8))
            } else {
                sb.write(32 + v.coerceIn(0, 223))
            }
        }
    }

    fun getMouseScrollSequence(isUp: Boolean, col: Int, row: Int): ByteArray {
        val button = if (isUp) 64 else 65
        return if (isMouseSgr) {
            "\u001b[<${button};${col};${row}M".toByteArray(StandardCharsets.UTF_8)
        } else if (isMouseUrxvt) {
            "\u001b[${button + 32};${col};${row}M".toByteArray(StandardCharsets.UTF_8)
        } else {
            val out = java.io.ByteArrayOutputStream(6)
            legacyMouse(out, button, col, row)
            out.toByteArray()
        }
    }

    fun getMouseClickSequence(button: Int, col: Int, row: Int): ByteArray {
        return if (isMouseSgr) {
            "\u001b[<${button};${col};${row}M\u001b[<${button};${col};${row}m".toByteArray(StandardCharsets.UTF_8)
        } else if (isMouseUrxvt) {
            "\u001b[${button + 32};${col};${row}M\u001b[${3 + 32};${col};${row}M".toByteArray(StandardCharsets.UTF_8)
        } else {
            val out = java.io.ByteArrayOutputStream(12)
            legacyMouse(out, button, col, row)
            legacyMouse(out, 3, col, row)
            out.toByteArray()
        }
    }

    fun resize(rows: Int, cols: Int) {
        lock.withLock {
            buffer.resize(rows, cols)
        }
        onScreenUpdate?.invoke()
    }

    /** What is on the screen and in the scrollback in the colors of a new scheme (see [TerminalColor.Remap]). */
    fun remapColors(remap: TerminalColor.Remap) {
        lock.withLock {
            buffer.remapColors(remap)
        }
        onScreenUpdate?.invoke()
    }

    private val utf8ByteBuffer: ByteBuffer = ByteBuffer.allocate(16384)

    fun processInput(bytes: ByteArray, offset: Int, length: Int) {
        if (length <= 0 || offset < 0 || offset + length > bytes.size) return
        lock.withLock {
            syncFrameEnded = false
            var pos = offset
            val end = offset + length
            while (pos < end) {
                val toPut = minOf(end - pos, utf8ByteBuffer.remaining())
                if (toPut <= 0) {
                    utf8ByteBuffer.clear()
                    continue
                }
                utf8ByteBuffer.put(bytes, pos, toPut)
                pos += toPut
                utf8ByteBuffer.flip()

                if (charBuffer.capacity() < utf8ByteBuffer.remaining() * 2) {
                    charBuffer = CharBuffer.allocate(utf8ByteBuffer.remaining() * 2 + 1024)
                }

                charBuffer.clear()
                utf8Decoder.decode(utf8ByteBuffer, charBuffer, false)
                charBuffer.flip()

                // Runs of printable characters in the normal state go to the buffer a line at a time
                val chars = charBuffer.array()
                val limit = charBuffer.arrayOffset() + charBuffer.limit()
                var i = charBuffer.arrayOffset() + charBuffer.position()
                while (i < limit) {
                    val c = chars[i]
                    if (state == State.NORMAL && c >= ' ') {
                        var j = i + 1
                        while (j < limit && chars[j] >= ' ') j++
                        if (graphicsActive) {
                            for (k in i until j) chars[k] = decGraphics(chars[k])
                        }
                        buffer.writeRun(chars, i, j)
                        i = j
                    } else {
                        processChar(c)
                        i++
                    }
                }
                charBuffer.position(charBuffer.limit())

                utf8ByteBuffer.compact()
            }
        }
        onScreenUpdate?.invoke()
    }

    private fun processChar(c: Char) {
        when (state) {
            State.NORMAL -> handleNormal(c)
            State.ESCAPE -> handleEscape(c)
            State.CSI -> handleCsi(c)
            State.OSC -> handleOsc(c)
            State.CHARSET -> handleCharset(c)
            State.STRING_IGNORE -> handleStringIgnore(c)
        }
    }

    private var stringIgnoreEscaped = false

    private fun handleStringIgnore(c: Char) {
        if (c == '\u0007') {
            state = State.NORMAL
            stringIgnoreEscaped = false
        } else if (c == '\u001b') {
            stringIgnoreEscaped = true
        } else if (stringIgnoreEscaped && c == '\\') {
            state = State.NORMAL
            stringIgnoreEscaped = false
        } else {
            stringIgnoreEscaped = false
        }
    }

    private fun handleCharset(c: Char) {
        // The designator of the set ESC ( / ESC ) chose for G0 / G1: '0' is DEC line drawing, the rest
        // (B for ASCII, A for British, the national sets) are drawn as ASCII
        when (charsetTarget) {
            0 -> g0Graphics = c == '0'
            1 -> g1Graphics = c == '0'
        }
        state = State.NORMAL
    }

    private fun handleNormal(c: Char) {
        when (c) {
            '\u001b' -> state = State.ESCAPE
            '\r' -> buffer.carriageReturn()
            '\n' -> buffer.newLine()
            '\b' -> {
                buffer.cursorCol = (buffer.cursorCol - 1).coerceAtLeast(0)
                buffer.isWrapPending = false
            }
            '\t' -> {
                val nextTab = (buffer.cursorCol / 8 + 1) * 8
                buffer.cursorCol = nextTab.coerceAtMost(buffer.cols - 1)
                buffer.isWrapPending = false
            }
            '\u0007' -> onBell?.invoke()
            '\u000e' -> useG1 = true  // SO: shift out to G1
            '\u000f' -> useG1 = false // SI: shift in to G0
            else -> {
                if (c >= ' ') {
                    buffer.writeChar(if (graphicsActive) decGraphics(c) else c)
                }
            }
        }
    }

    private var savedCursorRow = 0
    private var savedCursorCol = 0
    private var savedFg = TerminalColor.DEFAULT_FG
    private var savedBg = TerminalColor.DEFAULT_BG
    private var savedStyle: Byte = 0
    private var savedG0Graphics = false
    private var savedG1Graphics = false
    private var savedUseG1 = false

    /** DECSC: the cursor, the pen and the character sets. */
    private fun saveCursor() {
        savedCursorRow = buffer.cursorRow
        savedCursorCol = buffer.cursorCol
        savedFg = buffer.currentFg
        savedBg = buffer.currentBg
        savedStyle = buffer.currentStyle
        savedG0Graphics = g0Graphics
        savedG1Graphics = g1Graphics
        savedUseG1 = useG1
    }

    /** DECRC: what [saveCursor] saved (the home position and the default pen when nothing was saved). */
    private fun restoreCursor() {
        buffer.cursorRow = savedCursorRow.coerceIn(0, buffer.rows - 1)
        buffer.cursorCol = savedCursorCol.coerceIn(0, buffer.cols - 1)
        buffer.isWrapPending = false
        buffer.currentFg = savedFg
        buffer.currentBg = savedBg
        buffer.currentStyle = savedStyle
        g0Graphics = savedG0Graphics
        g1Graphics = savedG1Graphics
        useG1 = savedUseG1
    }

    /** What both resets put back: the modes, the pen, the character sets, the scroll region and the cursor. */
    private fun resetModes() {
        buffer.currentLink = null
        buffer.currentFg = TerminalColor.DEFAULT_FG
        buffer.currentBg = TerminalColor.DEFAULT_BG
        buffer.currentStyle = 0
        buffer.isCursorVisible = true
        buffer.scrollTop = 0
        buffer.scrollBottom = buffer.rows - 1
        buffer.isWrapPending = false
        isApplicationCursorKeys = false
        isBracketedPasteMode = false
        g0Graphics = false
        g1Graphics = false
        useG1 = false
        savedCursorRow = 0
        savedCursorCol = 0
        savedFg = TerminalColor.DEFAULT_FG
        savedBg = TerminalColor.DEFAULT_BG
        savedStyle = 0
        savedG0Graphics = false
        savedG1Graphics = false
        savedUseG1 = false
        if (syncUpdateSinceMs >= 0L) {
            syncUpdateSinceMs = -1L
            syncFrameEnded = true
        }
    }

    /** RIS (ESC c): as a new terminal: also the main screen, cleared, the mouse and the cursor style. */
    private fun fullReset() {
        resetModes()
        buffer.useAlternateScreen(false)
        buffer.eraseInDisplay(2)
        buffer.cursorRow = 0
        buffer.cursorCol = 0
        mouseMode = MouseMode.OFF
        isMouseSgr = false
        isMouseUrxvt = false
        isMouseUtf8 = false
        isFocusReportingMode = false
        cursorShape = CursorShape.BLOCK
        isCursorBlinking = false
    }

    /** DECSTR (CSI ! p): the soft reset, which leaves the screen and the cursor where they are. */
    private fun softReset() {
        resetModes()
    }

    private fun handleEscape(c: Char) {
        when (c) {
            '[' -> {
                state = State.CSI
                csiParams.clear()
                csiSub.clear()
                csiNextSub = false
                csiCurrentParam = 0
                csiHasParam = false
                csiPrefix = null
                csiIntermediate = null
            }
            ']' -> {
                state = State.OSC
                oscBuffer.setLength(0)
                oscOverflow = false
                oscEscaped = false
            }
            '(', ')', '*', '+' -> {
                // Character set selection (e.g. \e(B for US-ASCII, \e(0 for line drawing) of G0 to G3
                charsetTarget = c - '('
                state = State.CHARSET
            }
            '_', 'P', '^', 'X' -> {
                // APC (\e_), DCS (\eP), PM (\e^), SOS (\eX)
                state = State.STRING_IGNORE
                stringIgnoreEscaped = false
            }
            'c' -> { // Full reset (RIS)
                fullReset()
                state = State.NORMAL
            }
            '7' -> { // Save cursor (DECSC)
                saveCursor()
                state = State.NORMAL
            }
            '8' -> { // Restore cursor (DECRC)
                restoreCursor()
                state = State.NORMAL
            }
            'M' -> { // Reverse Index (RI)
                buffer.cursorRow = buffer.cursorRow.coerceIn(0, buffer.rows - 1)
                if (buffer.cursorRow == buffer.scrollTop) {
                    buffer.scrollDown(buffer.scrollTop, buffer.scrollBottom)
                } else {
                    buffer.cursorRow = (buffer.cursorRow - 1).coerceAtLeast(0)
                }
                buffer.isWrapPending = false
                state = State.NORMAL
            }
            'D' -> { // Index (IND)
                buffer.newLine()
                state = State.NORMAL
            }
            'E' -> { // Next Line (NEL)
                buffer.carriageReturn()
                buffer.newLine()
                state = State.NORMAL
            }
            '=', '>' -> { // Application / Normal keypad mode
                state = State.NORMAL
            }
            'H' -> { // Horizontal Tab Set
                state = State.NORMAL
            }
            else -> {
                state = State.NORMAL
            }
        }
    }

    private fun handleCsi(c: Char) {
        // Parameter prefix character (e.g. '?' for DEC private, '>' for secondary DA, '=', '<', '!')
        if (csiParams.isEmpty() && !csiHasParam && (c == '?' || c == '>' || c == '=' || c == '<' || c == '!')) {
            csiPrefix = c
            return
        }

        if (c in '0'..'9') {
            csiCurrentParam = minOf(MAX_CSI_PARAM, csiCurrentParam * 10 + (c - '0'))
            csiHasParam = true
            return
        }

        if (c == ';' || c == ':') {
            pushCsiParam(if (csiHasParam) csiCurrentParam else 0)
            csiNextSub = c == ':'
            csiCurrentParam = 0
            csiHasParam = false
            return
        }

        // Intermediate character (0x20 - 0x2F, e.g. space, $, ', ", *)
        if (c in ' '..'/' && c != ';') {
            csiIntermediate = c
            return
        }

        // Final character (0x40 - 0x7E)
        if (c in '@'..'~') {
            if (csiHasParam || csiNextSub) {
                pushCsiParam(csiCurrentParam)
            }
            executeCsi(c)
            state = State.NORMAL
            return
        }

        if (c == '\u001b') {
            state = State.ESCAPE
            return
        }

        // Any other character cancels CSI
        state = State.NORMAL
    }

    private fun pushCsiParam(value: Int) {
        if (csiParams.size >= MAX_CSI_PARAMS) return
        csiParams.add(value)
        csiSub.add(csiNextSub)
    }

    private fun executeCsi(cmd: Char) {
        val p1 = if (csiParams.isNotEmpty()) csiParams[0] else 0
        val p2 = if (csiParams.size > 1) csiParams[1] else 0
        // A cursor that is outside the screen (it never should be) is put back before it moves
        buffer.cursorRow = buffer.cursorRow.coerceIn(0, buffer.rows - 1)
        buffer.cursorCol = buffer.cursorCol.coerceIn(0, buffer.cols - 1)

        // An intermediate byte makes a different command of the same final byte (CSI Ps SP A is
        // "scroll right", not "cursor up"), so only the ones Cortex knows are run.
        if (csiIntermediate != null) {
            when {
                csiIntermediate == ' ' && cmd == 'q' && csiPrefix == null -> setCursorStyle(p1)
                csiIntermediate == '$' && cmd == 'p' -> reportMode(p1)
                csiIntermediate == '!' && cmd == 'p' -> softReset()
            }
            return
        }

        when (cmd) {
            'A' -> { // Cursor Up
                val count = if (p1 == 0) 1 else p1
                buffer.cursorRow = (buffer.cursorRow - count).coerceAtLeast(0)
                buffer.isWrapPending = false
            }
            'B', 'e' -> { // Cursor Down, Line Position Relative (VPR)
                val count = if (p1 == 0) 1 else p1
                buffer.cursorRow = (buffer.cursorRow + count).coerceIn(0, buffer.rows - 1)
                buffer.isWrapPending = false
            }
            'C', 'a' -> { // Cursor Forward, Character Position Relative (HPR)
                val count = if (p1 == 0) 1 else p1
                buffer.cursorCol = (buffer.cursorCol + count).coerceIn(0, buffer.cols - 1)
                buffer.isWrapPending = false
            }
            'D' -> { // Cursor Back
                val count = if (p1 == 0) 1 else p1
                buffer.cursorCol = (buffer.cursorCol - count).coerceAtLeast(0)
                buffer.isWrapPending = false
            }
            'E' -> { // Cursor Next Line (CNL)
                val count = if (p1 == 0) 1 else p1
                buffer.cursorRow = (buffer.cursorRow + count).coerceIn(0, buffer.rows - 1)
                buffer.cursorCol = 0
                buffer.isWrapPending = false
            }
            'F' -> { // Cursor Previous Line (CPL)
                val count = if (p1 == 0) 1 else p1
                buffer.cursorRow = (buffer.cursorRow - count).coerceAtLeast(0)
                buffer.cursorCol = 0
                buffer.isWrapPending = false
            }
            'G', '`' -> { // Cursor Character Absolute (CHA), Character Position Absolute (HPA)
                val col = if (p1 == 0) 1 else p1
                buffer.cursorCol = (col - 1).coerceIn(0, buffer.cols - 1)
                buffer.isWrapPending = false
            }
            'H', 'f' -> { // Cursor Position (1-indexed)
                val row = if (p1 == 0) 1 else p1
                val col = if (p2 == 0) 1 else p2
                buffer.cursorRow = (row - 1).coerceIn(0, buffer.rows - 1)
                buffer.cursorCol = (col - 1).coerceIn(0, buffer.cols - 1)
                buffer.isWrapPending = false
            }
            'I' -> { // Cursor Forward Tabulation (CHT)
                val count = (if (p1 == 0) 1 else p1).coerceAtMost(buffer.cols)
                for (k in 0 until count) {
                    val nextTab = (buffer.cursorCol / 8 + 1) * 8
                    buffer.cursorCol = nextTab.coerceAtMost(buffer.cols - 1)
                }
                buffer.isWrapPending = false
            }
            'J' -> { // Erase In Display
                buffer.isWrapPending = false
                buffer.eraseInDisplay(p1)
            }
            'K' -> { // Erase In Line
                buffer.isWrapPending = false
                buffer.eraseInLine(p1)
            }
            'L' -> { // Insert line: only inside the scroll region, and no more than it has
                if (buffer.cursorRow in buffer.scrollTop..buffer.scrollBottom) {
                    val count = (if (p1 == 0) 1 else p1).coerceAtMost(buffer.scrollBottom - buffer.cursorRow + 1)
                    for (i in 0 until count) {
                        buffer.scrollDown(buffer.cursorRow, buffer.scrollBottom)
                    }
                    buffer.cursorCol = 0
                }
                buffer.isWrapPending = false
            }
            'M' -> { // Delete line
                if (buffer.cursorRow in buffer.scrollTop..buffer.scrollBottom) {
                    val count = (if (p1 == 0) 1 else p1).coerceAtMost(buffer.scrollBottom - buffer.cursorRow + 1)
                    for (i in 0 until count) {
                        buffer.scrollUp(buffer.cursorRow, buffer.scrollBottom)
                    }
                    buffer.cursorCol = 0
                }
                buffer.isWrapPending = false
            }
            'P' -> { // Delete characters (DCH)
                val count = if (p1 == 0) 1 else p1
                buffer.isWrapPending = false
                val r = buffer.cursorRow.coerceIn(0, buffer.rows - 1)
                buffer.screen[r].deleteChars(buffer.cursorCol, count, buffer.currentFg, buffer.currentBg)
            }
            '@' -> { // Insert characters (ICH)
                val count = if (p1 == 0) 1 else p1
                buffer.isWrapPending = false
                val r = buffer.cursorRow.coerceIn(0, buffer.rows - 1)
                buffer.screen[r].insertChars(buffer.cursorCol, count, buffer.currentFg, buffer.currentBg)
            }
            'S' -> { // Scroll Up (SU): more lines than the region has clears it, as that many would
                if (csiPrefix != null) return
                val count = (if (p1 == 0) 1 else p1).coerceAtMost(buffer.scrollBottom - buffer.scrollTop + 1)
                for (i in 0 until count) {
                    buffer.scrollUp(buffer.scrollTop, buffer.scrollBottom)
                }
            }
            'T' -> { // Scroll Down (SD); with five parameters it is xterm's mouse highlight, not this
                if (csiPrefix != null || csiParams.size > 1) return
                val count = (if (p1 == 0) 1 else p1).coerceAtMost(buffer.scrollBottom - buffer.scrollTop + 1)
                for (i in 0 until count) {
                    buffer.scrollDown(buffer.scrollTop, buffer.scrollBottom)
                }
            }
            'X' -> { // Erase Characters (ECH)
                val count = if (p1 == 0) 1 else p1
                val r = buffer.cursorRow
                if (r in 0 until buffer.rows) {
                    val endCol = (buffer.cursorCol + count).coerceAtMost(buffer.cols)
                    for (c in buffer.cursorCol until endCol) {
                        buffer.screen[r].setChar(c, ' ', buffer.currentFg, buffer.currentBg, 0)
                    }
                }
                buffer.isWrapPending = false
            }
            'Z' -> { // Cursor Backward Tabulation (CBT)
                val count = (if (p1 == 0) 1 else p1).coerceAtMost(buffer.cols)
                for (k in 0 until count) {
                    val prevTab = if (buffer.cursorCol % 8 == 0) buffer.cursorCol - 8 else (buffer.cursorCol / 8) * 8
                    buffer.cursorCol = prevTab.coerceAtLeast(0)
                }
                buffer.isWrapPending = false
            }
            'd' -> { // Line Position Absolute (VPA)
                val row = if (p1 == 0) 1 else p1
                buffer.cursorRow = (row - 1).coerceIn(0, buffer.rows - 1)
                buffer.isWrapPending = false
            }
            'm' -> { // SGR (Select Graphic Rendition)
                // CSI > 4 ; 2 m (xterm modifyOtherKeys, sent by vim and others) is not a colour change.
                if (csiPrefix == null) handleSgr()
            }
            'n' -> { // Device Status Report (DSR)
                if (csiPrefix == null) {
                    if (p1 == 6) { // Cursor Position Report (CPR)
                        val row = (buffer.cursorRow + 1).coerceIn(1, buffer.rows)
                        val col = (buffer.cursorCol + 1).coerceIn(1, buffer.cols)
                        onSendResponse?.invoke("\u001b[${row};${col}R")
                    } else if (p1 == 5) { // Status Report
                        onSendResponse?.invoke("\u001b[0n") // OK
                    }
                }
            }
            'c' -> { // Device Attributes (DA)
                if (csiPrefix == '>') { // Secondary DA
                    onSendResponse?.invoke("\u001b[>0;10;0c")
                } else { // Primary DA
                    onSendResponse?.invoke("\u001b[?62;1;2;6;7;8;9c")
                }
            }
            't' -> { // Window Manipulation
                if (p1 == 18) { // Report terminal size in characters
                    onSendResponse?.invoke("\u001b[8;${buffer.rows};${buffer.cols}t")
                }
            }
            'r' -> { // Set Scroll Margins (DECSTBM); CSI ? Pm r restores DEC modes instead
                if (csiPrefix != null) return
                if (csiParams.isEmpty()) {
                    buffer.scrollTop = 0
                    buffer.scrollBottom = buffer.rows - 1
                } else {
                    val top = (p1 - 1).coerceIn(0, buffer.rows - 1)
                    val bottom = if (p2 == 0) buffer.rows - 1 else (p2 - 1).coerceIn(top, buffer.rows - 1)
                    buffer.scrollTop = top
                    buffer.scrollBottom = bottom
                }
                buffer.cursorRow = 0
                buffer.cursorCol = 0
                buffer.isWrapPending = false
            }
            'h' -> { // Set Mode
                val params = if (csiParams.isEmpty()) listOf(0) else csiParams
                for (p in params) {
                    if (csiPrefix == '?') {
                        when (p) {
                            1 -> isApplicationCursorKeys = true
                            9 -> mouseMode = MouseMode.X10
                            25 -> buffer.isCursorVisible = true
                            47, 1047, 1049 -> buffer.useAlternateScreen(true)
                            1000, 1001 -> mouseMode = MouseMode.VT200
                            1002 -> mouseMode = MouseMode.CELL_MOTION
                            1003 -> mouseMode = MouseMode.ALL_MOTION
                            1004 -> isFocusReportingMode = true
                            1005 -> isMouseUtf8 = true
                            1006 -> isMouseSgr = true
                            1015 -> isMouseUrxvt = true
                            2004 -> isBracketedPasteMode = true
                            2026 -> if (syncUpdateSinceMs < 0L) syncUpdateSinceMs = monotonicMs()
                        }
                    }
                }
            }
            'l' -> { // Reset Mode
                val params = if (csiParams.isEmpty()) listOf(0) else csiParams
                for (p in params) {
                    if (csiPrefix == '?') {
                        when (p) {
                            1 -> isApplicationCursorKeys = false
                            9, 1000, 1001, 1002, 1003 -> mouseMode = MouseMode.OFF
                            25 -> buffer.isCursorVisible = false
                            47, 1047, 1049 -> buffer.useAlternateScreen(false)
                            1004 -> isFocusReportingMode = false
                            1005 -> isMouseUtf8 = false
                            1006 -> isMouseSgr = false
                            1015 -> isMouseUrxvt = false
                            2004 -> isBracketedPasteMode = false
                            2026 -> if (syncUpdateSinceMs >= 0L) {
                                syncUpdateSinceMs = -1L
                                syncFrameEnded = true
                            }
                        }
                    }
                }
            }
            // With a prefix these are other commands: CSI ? s saves DEC modes, and CSI ? u / > u / = u / < u
            // are the kitty keyboard protocol (fish and neovim send CSI ? u at start-up).
            's' -> if (csiPrefix == null) { // Save Cursor
                saveCursor()
            }
            'u' -> if (csiPrefix == null) { // Restore Cursor
                restoreCursor()
            }
            'p' -> if (csiPrefix == '!') { // Soft reset (DECSTR)
                softReset()
            }
        }
    }

    /** DECSCUSR: 1/2 block, 3/4 underline, 5/6 bar (odd blinks, even is steady), 0 the default. */
    private fun setCursorStyle(ps: Int) {
        val shape = when (ps) {
            0, 1, 2 -> CursorShape.BLOCK
            3, 4 -> CursorShape.UNDERLINE
            5, 6 -> CursorShape.BAR
            else -> return
        }
        cursorShape = shape
        isCursorBlinking = ps % 2 == 1
    }

    /**
     * DECRQM (CSI ? Ps $ p, CSI Ps $ p): reports whether a mode is set (1), reset (2), always set (3),
     * or unknown (0). Programs use it to find out whether the terminal supports a mode such as 2026.
     */
    private fun reportMode(mode: Int) {
        if (csiPrefix != '?') {
            onSendResponse?.invoke("\u001b[$mode;0\$y")
            return
        }
        fun flag(set: Boolean) = if (set) 1 else 2
        val status = when (mode) {
            1 -> flag(isApplicationCursorKeys)
            7 -> 3 // autowrap cannot be turned off
            9 -> flag(mouseMode == MouseMode.X10)
            25 -> flag(buffer.isCursorVisible)
            47, 1047, 1049 -> flag(buffer.isAlternate)
            1000, 1001 -> flag(mouseMode == MouseMode.VT200)
            1002 -> flag(mouseMode == MouseMode.CELL_MOTION)
            1003 -> flag(mouseMode == MouseMode.ALL_MOTION)
            1004 -> flag(isFocusReportingMode)
            1005 -> flag(isMouseUtf8)
            1006 -> flag(isMouseSgr)
            1015 -> flag(isMouseUrxvt)
            2004 -> flag(isBracketedPasteMode)
            2026 -> flag(syncUpdateSinceMs >= 0L)
            else -> 0
        }
        onSendResponse?.invoke("\u001b[?$mode;$status\$y")
    }

    private fun handleSgr() {
        if (csiParams.isEmpty()) {
            buffer.currentFg = TerminalColor.DEFAULT_FG
            buffer.currentBg = TerminalColor.DEFAULT_BG
            buffer.currentStyle = 0
            return
        }

        var i = 0
        while (i < csiParams.size) {
            val code = csiParams[i]
            // The sub-parameters of this one (38:2::R:G:B, 4:3), which belong to it alone
            var subEnd = i + 1
            while (subEnd < csiParams.size && csiSub[subEnd]) subEnd++
            val subs = csiParams.subList(i + 1, subEnd)
            when (code) {
                0 -> {
                    buffer.currentFg = TerminalColor.DEFAULT_FG
                    buffer.currentBg = TerminalColor.DEFAULT_BG
                    buffer.currentStyle = 0
                }
                1 -> buffer.currentStyle = (buffer.currentStyle.toInt() or 1).toByte() // Bold
                // Underline; 4:0 is "no underline" and 4:1 to 4:5 are kinds of it (all drawn as one)
                4 -> buffer.currentStyle = if (subs.isNotEmpty() && subs[0] == 0) {
                    (buffer.currentStyle.toInt() and 2.inv()).toByte()
                } else {
                    (buffer.currentStyle.toInt() or 2).toByte()
                }
                7 -> buffer.currentStyle = (buffer.currentStyle.toInt() or 4).toByte() // Reverse
                22 -> buffer.currentStyle = (buffer.currentStyle.toInt() and 1.inv()).toByte() // Bold off
                24 -> buffer.currentStyle = (buffer.currentStyle.toInt() and 2.inv()).toByte() // Underline off
                27 -> buffer.currentStyle = (buffer.currentStyle.toInt() and 4.inv()).toByte() // Reverse off
                in 30..37 -> buffer.currentFg = TerminalColor.ANSI_COLORS[code - 30]
                38, 48, 58 -> { // Extended foreground, background, underline color (the last is not drawn)
                    val color: Int?
                    if (subs.isNotEmpty()) {
                        color = extendedColor(subs, 0, true)
                    } else {
                        val rest = csiParams.subList(i + 1, csiParams.size)
                        color = extendedColor(rest, 0, false)
                        // The parameters of the color are the next ones: 5;N or 2;R;G;B
                        subEnd = when {
                            rest.size >= 2 && rest[0] == 5 -> i + 3
                            rest.size >= 4 && rest[0] == 2 -> i + 5
                            else -> csiParams.size // a cut-off color: what is left means nothing
                        }
                    }
                    if (color != null) {
                        when (code) {
                            38 -> buffer.currentFg = color
                            48 -> buffer.currentBg = color
                        }
                    }
                }
                39 -> buffer.currentFg = TerminalColor.DEFAULT_FG
                in 40..47 -> buffer.currentBg = TerminalColor.ANSI_COLORS[code - 40]
                49 -> buffer.currentBg = TerminalColor.DEFAULT_BG
                in 90..97 -> buffer.currentFg = TerminalColor.ANSI_COLORS[code - 90 + 8]
                in 100..107 -> buffer.currentBg = TerminalColor.ANSI_COLORS[code - 100 + 8]
            }
            i = subEnd
        }
    }

    /**
     * The color of 38/48/58 from [p] (from [at] on): 5;N of the 256 colors or 2;R;G;B. With colons
     * ([colon]) the true color may have the color space before R (38:2::R:G:B or 38:2:0:R:G:B) or not
     * (38:2:R:G:B). Null when it is not one.
     */
    private fun extendedColor(p: List<Int>, at: Int, colon: Boolean): Int? {
        if (p.size <= at) return null
        return when (p[at]) {
            5 -> if (p.size > at + 1) TerminalColor.COLOR_PALETTE[p[at + 1].coerceIn(0, 255)] else null
            2 -> {
                val first = if (colon && p.size >= at + 5) at + 2 else at + 1
                if (p.size < first + 3) {
                    null
                } else {
                    Color.rgb(p[first].coerceIn(0, 255), p[first + 1].coerceIn(0, 255), p[first + 2].coerceIn(0, 255))
                }
            }
            else -> null
        }
    }

    private fun handleOsc(c: Char) {
        if (oscEscaped) {
            oscEscaped = false
            if (c == '\\') { // ST
                finishOsc()
                return
            }
            // An ESC that is not the start of ST ends the string (as in xterm) and begins a new sequence
            finishOsc()
            state = State.ESCAPE
            handleEscape(c)
            return
        }
        when (c) {
            '\u0007' -> finishOsc()
            '\u001b' -> oscEscaped = true
            '\u0018', '\u001a' -> { // CAN and SUB cancel the string
                oscBuffer.setLength(0)
                oscOverflow = false
                state = State.NORMAL
            }
            else -> {
                val limit = if (oscBuffer.startsWith("52;")) MAX_OSC52_CHARS else MAX_OSC_CHARS
                if (oscBuffer.length < limit) {
                    oscBuffer.append(c)
                } else {
                    oscOverflow = true
                }
            }
        }
    }

    private fun finishOsc() {
        val fullStr = oscBuffer.toString()
        oscBuffer.setLength(0)
        val overflow = oscOverflow
        oscOverflow = false
        state = State.NORMAL
        dispatchOsc(fullStr, overflow)
    }

    private fun dispatchOsc(full: String, overflow: Boolean) {
        val sep = full.indexOf(';')
        if (sep < 0) return
        val arg = full.substring(sep + 1)
        when (full.substring(0, sep)) {
            "0", "2" -> onTitleChange?.invoke(arg)
            // A cut-off payload would be a corrupt link target / clipboard, so these are all-or-nothing.
            "8" -> if (!overflow) handleHyperlink(arg)
            "52" -> if (!overflow) handleClipboard(arg)
            "133" -> handleShellIntegration(arg)
        }
    }

    /** OSC 8 ; params ; URI. An empty URI closes the link. */
    private fun handleHyperlink(arg: String) {
        val idx = arg.indexOf(';')
        if (idx < 0) return
        val uri = arg.substring(idx + 1)
        buffer.currentLink = if (uri.isEmpty() || uri.length > MAX_LINK_CHARS) {
            null
        } else if (uri.all { it.code in 0x21..0x7e }) {
            uri
        } else {
            null
        }
    }

    /** OSC 52 ; selection ; base64. Only writing is supported: a "?" query is never answered. */
    private fun handleClipboard(arg: String) {
        val idx = arg.indexOf(';')
        if (idx < 0) return
        val data = arg.substring(idx + 1)
        if (data.isEmpty() || data == "?") return
        val bytes = Base64Lenient.decode(data, MAX_OSC52_BYTES) ?: return
        if (bytes.isEmpty()) return
        onClipboardSet?.invoke(String(bytes, StandardCharsets.UTF_8))
    }

    /** OSC 133 ; D closes any stray open hyperlink; all other marks are ignored. */
    private fun handleShellIntegration(arg: String) {
        if (arg.firstOrNull() == 'D') {
            buffer.currentLink = null
        }
    }
}
