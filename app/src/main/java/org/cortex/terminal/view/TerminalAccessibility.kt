package org.cortex.terminal.view

import android.content.Context
import android.os.Build
import android.os.Bundle
import android.os.SystemClock
import android.text.InputType
import android.view.KeyEvent
import android.view.accessibility.AccessibilityEvent
import android.view.accessibility.AccessibilityManager
import android.view.accessibility.AccessibilityNodeInfo
import android.view.accessibility.AccessibilityNodeInfo.AccessibilityAction
import org.cortex.terminal.R
import org.cortex.terminal.emulator.KeyMapper
import kotlin.concurrent.withLock

/**
 * The terminal as a text field for screen readers (#122): the text on the screen, the cursor in it, and
 * the actions that move the cursor, select, cut, copy, paste and edit.
 *
 * The text on the screen is the programs'. What a screen reader may change is the line the cursor is in,
 * the command line at a prompt, and it is changed the way a user would: with the arrow keys, Backspace
 * and typing. Everywhere else on the screen the screen reader's cursor only reads: it is kept here
 * ([readingStart], [readingEnd]) and the terminal's cursor stays where it is, until something is typed.
 */
internal class TerminalAccessibility(private val view: TerminalView) {

    private val manager = view.context.getSystemService(Context.ACCESSIBILITY_SERVICE) as? AccessibilityManager

    /** The place, or the selection, the screen reader asked for; -1 while it is the terminal's own cursor. */
    private var readingStart = -1
    private var readingEnd = -1

    /** Where the arrow keys that were sent take the cursor, until the program has answered them. */
    private var expectedCursor = -1
    private var expectedSince = 0L

    @Volatile
    private var answered = true

    /** What the screen reader was last told of. */
    private var told = ScreenText.EMPTY
    private var toldCursor = 0

    private val updatePending = java.util.concurrent.atomic.AtomicBoolean(false)
    private val updateRunnable = Runnable {
        updatePending.set(false)
        tellOfChanges()
    }

    /** New output is on the screen (called on the PTY reader thread). */
    fun onOutput() {
        answered = true
        if (manager?.isEnabled != true) return
        if (updatePending.compareAndSet(false, true) && !view.postDelayed(updateRunnable, UPDATE_MS)) updatePending.set(false)
    }

    fun onDetached() {
        view.removeCallbacks(updateRunnable)
        updatePending.set(false)
    }

    /** Something was typed, or the selection is gone: the cursor is the terminal's again. */
    fun onTyped() {
        readingStart = -1
        readingEnd = -1
    }

    fun onSessionChanged() {
        onTyped()
        expectedCursor = -1
        answered = true
        onOutput()
    }

    /** The text on the screen now ([scrolledBack]: with the part of the scrollback that is shown). */
    fun screenText(scrolledBack: Boolean = true): ScreenText {
        val emulator = view.session?.emulator ?: return ScreenText.EMPTY
        return emulator.lock.withLock {
            val buffer = emulator.buffer
            val offset = if (scrolledBack) view.scrollOffset else 0
            val rows = minOf(view.rows, buffer.screen.size)
            val cursorRow = if (offset == 0) buffer.cursorRow else -1
            val cursorCol = if (buffer.isWrapPending) buffer.cols else buffer.cursorCol
            ScreenText.of(rows, cursorRow, cursorCol) { r -> buffer.getVisibleRow(r, offset) }
        }
    }

    /** The selection as the screen reader is told of it: its start and its end, the same for a cursor. */
    private fun selection(screen: ScreenText): Pair<Int, Int> {
        if (readingEnd in 0..screen.text.length && readingStart in 0..screen.text.length) return readingStart to readingEnd
        if (view.isSelecting) {
            val sel = view.selectionOnScreen()
            return screen.range(sel[0], sel[1], sel[2], sel[3])
        }
        return screen.cursor to screen.cursor
    }

    fun fill(info: AccessibilityNodeInfo) {
        info.className = "android.widget.EditText"
        info.isFocusable = true
        info.isFocused = view.isFocused
        if (view.session == null) {
            info.contentDescription = view.context.getString(R.string.terminal_screen_inactive_desc)
            return
        }
        // The text is what the node says: with a description as well, screen readers read that instead,
        // and what they say of the cursor would not fit it
        val screen = screenText()
        val description = view.context.getString(R.string.terminal_screen_desc, view.cols, view.rows)
        info.text = screen.text
        info.contentDescription = if (screen.text.isEmpty() && Build.VERSION.SDK_INT < Build.VERSION_CODES.O) description else null
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) info.hintText = description
        info.isEditable = true
        info.isMultiLine = true
        info.inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        val (start, end) = selection(screen)
        info.setTextSelection(start, end)
        info.movementGranularities = AccessibilityNodeInfo.MOVEMENT_GRANULARITY_CHARACTER or
            AccessibilityNodeInfo.MOVEMENT_GRANULARITY_WORD or AccessibilityNodeInfo.MOVEMENT_GRANULARITY_LINE or
            AccessibilityNodeInfo.MOVEMENT_GRANULARITY_PARAGRAPH or AccessibilityNodeInfo.MOVEMENT_GRANULARITY_PAGE
        info.addAction(AccessibilityAction.ACTION_NEXT_AT_MOVEMENT_GRANULARITY)
        info.addAction(AccessibilityAction.ACTION_PREVIOUS_AT_MOVEMENT_GRANULARITY)
        info.addAction(AccessibilityAction.ACTION_SET_SELECTION)
        info.addAction(AccessibilityAction.ACTION_SET_TEXT)
        info.addAction(AccessibilityAction.ACTION_PASTE)
        if (view.isSelecting) {
            info.addAction(AccessibilityAction.ACTION_COPY)
            info.addAction(AccessibilityAction.ACTION_CUT)
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) info.addAction(AccessibilityAction.ACTION_IME_ENTER)
        val history = view.historySize
        info.isScrollable = history > 0
        if (view.scrollOffset < history) info.addAction(AccessibilityAction.ACTION_SCROLL_BACKWARD)
        if (view.scrollOffset > 0) info.addAction(AccessibilityAction.ACTION_SCROLL_FORWARD)
    }

    /** Does the action, or null when it is not one of the terminal's. */
    fun perform(action: Int, arguments: Bundle?): Boolean? {
        if (view.session == null) return null
        when (action) {
            AccessibilityNodeInfo.ACTION_SET_SELECTION -> {
                val start = arguments?.getInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_START_INT, -1) ?: -1
                val end = arguments?.getInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_END_INT, -1) ?: -1
                return setSelection(start, end)
            }
            AccessibilityNodeInfo.ACTION_NEXT_AT_MOVEMENT_GRANULARITY,
            AccessibilityNodeInfo.ACTION_PREVIOUS_AT_MOVEMENT_GRANULARITY -> {
                val granularity = arguments?.getInt(AccessibilityNodeInfo.ACTION_ARGUMENT_MOVEMENT_GRANULARITY_INT) ?: 0
                val extend = arguments?.getBoolean(AccessibilityNodeInfo.ACTION_ARGUMENT_EXTEND_SELECTION_BOOLEAN) ?: false
                return traverse(action, granularity, extend)
            }
            AccessibilityNodeInfo.ACTION_SET_TEXT ->
                return setText(arguments?.getCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE)?.toString() ?: "")
            AccessibilityNodeInfo.ACTION_COPY -> return view.copySelectionToClipboard().also { onTyped() }
            AccessibilityNodeInfo.ACTION_CUT -> return view.cutSelectionToClipboard().also { onTyped() }
            AccessibilityNodeInfo.ACTION_PASTE -> {
                view.pasteFromClipboard()
                return true
            }
            AccessibilityAction.ACTION_SCROLL_BACKWARD.id -> return scroll(view.rows - 1)
            AccessibilityAction.ACTION_SCROLL_FORWARD.id -> return scroll(1 - view.rows)
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R && action == AccessibilityAction.ACTION_IME_ENTER.id) {
            return view.sendKeySequence(KeyEvent.KEYCODE_ENTER)
        }
        return null
    }

    private fun scroll(lines: Int): Boolean {
        val to = (view.scrollOffset + lines).coerceIn(0, view.historySize)
        if (to == view.scrollOffset) return false
        view.showScrollback(to)
        onTyped()
        tellOfChanges()
        return true
    }

    private fun setSelection(start: Int, end: Int): Boolean {
        val screen = screenText()
        if (start == -1 && end == -1) { // without arguments the selection is taken away
            view.clearSelection()
            onTyped()
            return true
        }
        if (start !in 0..screen.text.length || end !in 0..screen.text.length) return false
        if (start == end) {
            view.clearSelection()
            moveCursor(screen, end)
        } else {
            select(screen, minOf(start, end), maxOf(start, end))
        }
        readingStart = start
        readingEnd = end
        tellOfSelection(screen, start, end)
        return true
    }

    private fun traverse(action: Int, granularity: Int, extend: Boolean): Boolean {
        val unit = when (granularity) {
            AccessibilityNodeInfo.MOVEMENT_GRANULARITY_CHARACTER -> ScreenText.TextUnit.CHARACTER
            AccessibilityNodeInfo.MOVEMENT_GRANULARITY_WORD -> ScreenText.TextUnit.WORD
            AccessibilityNodeInfo.MOVEMENT_GRANULARITY_LINE,
            AccessibilityNodeInfo.MOVEMENT_GRANULARITY_PARAGRAPH -> ScreenText.TextUnit.LINE
            AccessibilityNodeInfo.MOVEMENT_GRANULARITY_PAGE -> ScreenText.TextUnit.PAGE
            else -> return false
        }
        val forward = action == AccessibilityNodeInfo.ACTION_NEXT_AT_MOVEMENT_GRANULARITY
        val screen = screenText()
        val (anchor, from) = selection(screen)
        val (segmentStart, segmentEnd) = screen.segment(from, unit, forward) ?: return false
        val to = if (forward) segmentEnd else segmentStart
        if (!setSelection(if (extend) anchor else to, to)) return false
        val event = event(AccessibilityEvent.TYPE_VIEW_TEXT_TRAVERSED_AT_MOVEMENT_GRANULARITY)
        event.fromIndex = segmentStart
        event.toIndex = segmentEnd
        event.action = action
        event.movementGranularity = granularity
        event.text.add(screen.text)
        send(event)
        return true
    }

    private fun select(screen: ScreenText, from: Int, to: Int) {
        // The last character is in the selection; a line break has no cell of its own
        var last = to - 1
        while (last > from && screen.text[last] == '\n') last--
        view.selectOnScreen(screen.row(from), screen.col(from), screen.row(last), screen.col(last))
    }

    /** Moves the terminal's cursor to a place of its own line, with the arrow keys. */
    private fun moveCursor(screen: ScreenText, to: Int) {
        val session = view.session ?: return
        if (view.scrollOffset != 0 || !session.isRunning || !screen.isOnCursorLine(to)) return
        val keys = arrows(screen, currentCursor(screen), to)
        if (keys.isEmpty()) return
        answered = false
        expectedCursor = to
        expectedSince = SystemClock.uptimeMillis()
        session.write(keys)
    }

    /** Where the cursor is: until the program has moved it, where the keys that were sent take it. */
    private fun currentCursor(screen: ScreenText): Int {
        val waiting = !answered && screen.isOnCursorLine(expectedCursor) && SystemClock.uptimeMillis() - expectedSince < ANSWER_MS
        return if (waiting) expectedCursor else screen.cursor
    }

    /** The arrow keys from one place of the cursor's line to another. */
    private fun arrows(screen: ScreenText, from: Int, to: Int): ByteArray {
        val key = KeyMapper.getEscapeSequence(
            if (to < from) KeyEvent.KEYCODE_DPAD_LEFT else KeyEvent.KEYCODE_DPAD_RIGHT,
            false, false, view.session?.emulator?.isApplicationCursorKeys == true, false
        ) ?: return ByteArray(0)
        return repeated(key, screen.charactersBetween(from, to))
    }

    private fun repeated(key: ByteArray, times: Int): ByteArray = ByteArray(key.size * times) { key[it % key.size] }

    /**
     * Takes away the characters from [from] until [to] of the cursor's line and types [text] there: the
     * cursor goes to the end of them, then Backspace. False when they are not all in that line, or a
     * full-screen program is running, whose keys mean other things.
     */
    fun replaceOnCursorLine(from: Int, to: Int, text: String = "", screen: ScreenText = screenText(scrolledBack = false)): Boolean {
        val session = view.session ?: return false
        if (!session.isRunning || session.emulator.buffer.isAlternate) return false
        if (from > to || !screen.isOnCursorLine(from) || !screen.isOnCursorLine(to)) return false
        val backspace = KeyMapper.getEscapeSequence(KeyEvent.KEYCODE_DEL, false, false, false, false) ?: return false
        val keys = arrows(screen, currentCursor(screen), to) + repeated(backspace, screen.charactersBetween(from, to)) +
            text.toByteArray(Charsets.UTF_8)
        view.showScrollback(0)
        view.clearSelection()
        onTyped()
        if (keys.isNotEmpty()) session.write(keys)
        return true
    }

    /** The whole text again with a change in it, which is how some screen readers edit: only the change is typed. */
    private fun setText(new: String): Boolean {
        val screen = screenText()
        val old = screen.text
        if (view.scrollOffset != 0) return false
        var from = 0
        while (from < old.length && from < new.length && old[from] == new[from]) from++
        if (from > 0 && Character.isHighSurrogate(old[from - 1])) from--
        var tail = 0
        while (tail < old.length - from && tail < new.length - from && old[old.length - 1 - tail] == new[new.length - 1 - tail]) tail++
        if (tail > 0 && Character.isLowSurrogate(old[old.length - tail])) tail--
        return replaceOnCursorLine(from, old.length - tail, view.sanitizePastedText(new.substring(from, new.length - tail)), screen)
    }

    /**
     * Tells the screen reader what changed on the screen since the last time. A change in the cursor's
     * line is what a text field tells when it is typed in; anything else is output, and the screen
     * reader is only told that the text it has is old.
     */
    private fun tellOfChanges() {
        if (manager?.isEnabled != true || view.session == null) return
        val screen = screenText()
        val old = told.text
        val new = screen.text
        val oldLine = told.lineStart(told.cursor)
        if (new != old) {
            var from = 0
            while (from < old.length && from < new.length && old[from] == new[from]) from++
            var tail = 0
            while (tail < old.length - from && tail < new.length - from && old[old.length - 1 - tail] == new[new.length - 1 - tail]) tail++
            if (readingEnd >= 0 && maxOf(readingStart, readingEnd) > from) onTyped() // the text read is another one
            val typedIn = from >= oldLine && screen.lineStart(screen.cursor) == oldLine && !new.substring(from, new.length - tail).contains('\n')
            if (typedIn) {
                val event = event(AccessibilityEvent.TYPE_VIEW_TEXT_CHANGED)
                event.fromIndex = from
                event.removedCount = old.length - tail - from
                event.addedCount = new.length - tail - from
                event.beforeText = old
                event.text.add(new)
                send(event)
            } else {
                val event = event(AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED)
                event.contentChangeTypes = AccessibilityEvent.CONTENT_CHANGE_TYPE_TEXT
                send(event)
                told = screen
                toldCursor = screen.cursor
                return
            }
        }
        // The cursor is where the screen reader put it: from here on it is the terminal's own again
        if (readingEnd >= 0 && readingStart == readingEnd && readingEnd == screen.cursor) onTyped()
        told = screen
        if (readingEnd < 0 && screen.cursor != toldCursor) tellOfSelection(screen, screen.cursor, screen.cursor)
    }

    private fun tellOfSelection(screen: ScreenText, start: Int, end: Int) {
        told = screen
        toldCursor = end
        if (manager?.isEnabled != true) return
        val event = event(AccessibilityEvent.TYPE_VIEW_TEXT_SELECTION_CHANGED)
        event.fromIndex = start
        event.toIndex = end
        event.itemCount = screen.text.length
        event.text.add(screen.text)
        send(event)
    }

    private fun event(type: Int): AccessibilityEvent {
        @Suppress("DEPRECATION")
        val event = AccessibilityEvent.obtain(type)
        event.className = "android.widget.EditText"
        event.packageName = view.context.packageName
        event.isEnabled = view.isEnabled
        event.setSource(view)
        return event
    }

    private fun send(event: AccessibilityEvent) {
        if (manager?.isEnabled == true) view.parent?.requestSendAccessibilityEvent(view, event)
    }

    private companion object {
        /** How long output is collected before the screen reader is told, as Android's own views do. */
        const val UPDATE_MS = 100L

        /** How long the program has to move the cursor before its place on the screen counts again. */
        const val ANSWER_MS = 500L
    }
}
