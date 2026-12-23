package org.cortex.terminal.view

import android.content.Context
import android.os.Bundle
import android.view.accessibility.AccessibilityEvent
import android.view.accessibility.AccessibilityManager
import android.view.accessibility.AccessibilityNodeInfo
import android.widget.FrameLayout
import androidx.appcompat.app.AppCompatActivity
import org.cortex.terminal.R
import org.cortex.terminal.emulator.TerminalColor
import org.cortex.terminal.session.TerminalSession
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowLooper
import java.io.ByteArrayOutputStream
import java.util.concurrent.TimeUnit

/** The terminal as a screen reader sees and uses it (#122). */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class TerminalAccessibilityTest {

    private lateinit var view: TerminalView
    private lateinit var session: TerminalSession
    private val sent = ByteArrayOutputStream()
    private val events = mutableListOf<AccessibilityEvent>()

    private val left = "\u001b[D"
    private val right = "\u001b[C"
    private val del = "\u007f"

    @Before
    fun setUp() {
        TerminalColor.applyTheme("catppuccin")
        Chrome.apply(TerminalColor.SCHEMES.getValue("catppuccin"))
        val activity = Robolectric.buildActivity(AppCompatActivity::class.java).create().start().resume().visible().get()
        activity.setTheme(R.style.Theme_Cortex)
        shadowOf(activity.getSystemService(Context.ACCESSIBILITY_SERVICE) as AccessibilityManager).setEnabled(true)
        session = TerminalSession(activity).apply {
            markRunningForTest(true)
            testOutputObserver = { bytes -> sent.write(bytes) }
        }
        view = TerminalView(activity)
        val parent = object : FrameLayout(activity) {
            override fun requestSendAccessibilityEvent(child: android.view.View, event: AccessibilityEvent): Boolean {
                events.add(AccessibilityEvent(event))
                return true
            }
        }
        parent.addView(view)
        activity.setContentView(parent)
        view.session = session
    }

    private fun output(s: String) {
        val b = s.toByteArray()
        session.emulator.processInput(b, 0, b.size)
        ShadowLooper.idleMainLooper(300, TimeUnit.MILLISECONDS)
    }

    private fun node(): AccessibilityNodeInfo = view.createAccessibilityNodeInfo()

    private fun sent(): String = sent.toString("UTF-8").also { sent.reset() }

    private fun select(start: Int, end: Int = start): Boolean =
        view.performAccessibilityAction(AccessibilityNodeInfo.ACTION_SET_SELECTION, Bundle().apply {
            putInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_START_INT, start)
            putInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_END_INT, end)
        })

    private fun move(forward: Boolean, granularity: Int, extend: Boolean = false): Boolean = view.performAccessibilityAction(
        if (forward) AccessibilityNodeInfo.ACTION_NEXT_AT_MOVEMENT_GRANULARITY else AccessibilityNodeInfo.ACTION_PREVIOUS_AT_MOVEMENT_GRANULARITY,
        Bundle().apply {
            putInt(AccessibilityNodeInfo.ACTION_ARGUMENT_MOVEMENT_GRANULARITY_INT, granularity)
            putBoolean(AccessibilityNodeInfo.ACTION_ARGUMENT_EXTEND_SELECTION_BOOLEAN, extend)
        }
    )

    private fun setText(text: String): Boolean = view.performAccessibilityAction(AccessibilityNodeInfo.ACTION_SET_TEXT, Bundle().apply {
        putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, text)
    })

    private val char = AccessibilityNodeInfo.MOVEMENT_GRANULARITY_CHARACTER
    private val word = AccessibilityNodeInfo.MOVEMENT_GRANULARITY_WORD
    private val line = AccessibilityNodeInfo.MOVEMENT_GRANULARITY_LINE

    @Test
    fun theNodeIsATextFieldWithTheCursorInTheText() {
        output("Welcome\r\n\r\n$ echo hello world")
        val node = node()
        assertEquals("Welcome\n$ echo hello world", node.text.toString())
        assertNull("a description would be read instead of the text", node.contentDescription)
        assertTrue(node.hintText.toString().isNotEmpty())
        assertTrue(node.isEditable)
        assertEquals(node.text.length, node.textSelectionStart)
        assertEquals(node.text.length, node.textSelectionEnd)
        val actions = node.actionList.map { it.id }
        assertTrue(AccessibilityNodeInfo.ACTION_SET_SELECTION in actions)
        assertTrue(AccessibilityNodeInfo.ACTION_NEXT_AT_MOVEMENT_GRANULARITY in actions)
        assertTrue(AccessibilityNodeInfo.ACTION_PREVIOUS_AT_MOVEMENT_GRANULARITY in actions)
        assertTrue(AccessibilityNodeInfo.ACTION_SET_TEXT in actions)
        assertEquals(char, node.movementGranularities and char)
    }

    @Test
    fun theSpacesTypedBeforeTheCursorAreInTheText() {
        output("$ ls  ")
        assertEquals("$ ls  ", node().text.toString())
        assertEquals(6, node().textSelectionStart)
        // The prompt alone, and a line with nothing on it
        output("\r\n")
        assertEquals("$ ls\n", node().text.toString())
        assertEquals(5, node().textSelectionStart)
    }

    @Test
    fun settingTheSelectionMovesTheCursorWithTheArrowKeys() {
        output("$ echo hello world")
        assertTrue(select(13)) // before "world"
        assertEquals(left.repeat(5), sent())
        assertEquals("told at once, not when the program has answered", 13, node().textSelectionStart)
        output("\b".repeat(5))
        assertEquals(13, node().textSelectionStart)
        assertTrue(select(15))
        assertEquals(right.repeat(2), sent())
        // Without waiting for the program: from where the keys that were sent take it
        assertTrue(select(16))
        assertEquals(right, sent())
        assertFalse("outside the text", select(100))
        assertEquals("", sent())
    }

    @Test
    fun theArrowKeysAreTheOnesTheProgramAskedFor() {
        output("\u001b[?1h$ ab")
        assertTrue(select(3))
        assertEquals("\u001bOD", sent())
    }

    @Test
    fun charactersAndWordsAreSteppedOver() {
        output("$ echo hello world")
        events.clear()
        assertTrue(move(false, char))
        assertEquals(left, sent())
        output("\b")
        assertEquals(17, node().textSelectionStart)
        val traversed = events.single { it.eventType == AccessibilityEvent.TYPE_VIEW_TEXT_TRAVERSED_AT_MOVEMENT_GRANULARITY }
        assertEquals(17, traversed.fromIndex)
        assertEquals(18, traversed.toIndex)
        assertEquals(char, traversed.movementGranularity)
        assertEquals("$ echo hello world", traversed.text.single().toString())
        // One selection event: the program's answer is not told a second time
        assertEquals(1, events.count { it.eventType == AccessibilityEvent.TYPE_VIEW_TEXT_SELECTION_CHANGED })

        assertTrue(move(false, word))
        assertEquals(left.repeat(4), sent())
        output("\b".repeat(4))
        assertTrue(move(false, word))
        assertEquals(left.repeat(6), sent())
        output("\b".repeat(6))
        assertEquals(7, node().textSelectionStart)
        assertTrue(move(true, word))
        assertEquals(right.repeat(5), sent())
        output("\u001b[5C")
        assertTrue(move(true, line))
        assertEquals(right.repeat(6), sent())
        output("\u001b[6C")
        assertFalse("nothing after it", move(true, char))
    }

    @Test
    fun theOutputIsReadWithoutKeys() {
        output("first line\r\n$ echo")
        assertTrue(select(0))
        assertEquals("", sent())
        assertEquals(0, node().textSelectionStart)
        assertTrue(move(true, word))
        assertEquals(5, node().textSelectionStart)
        assertTrue(move(true, line))
        assertEquals(10, node().textSelectionStart)
        assertEquals("", sent())
        // Typing is on the command line again
        view.sendText("x")
        output("x")
        assertEquals("first line\n$ echox".length, node().textSelectionStart)
    }

    @Test
    fun wideCharactersAndEmojiAreOneKeyEach() {
        output("$ 你好 😀 x")
        assertEquals("$ 你好 😀 x", node().text.toString())
        assertTrue(select(2))
        assertEquals(left.repeat(6), sent())
        output("\u001b[H\u001b[2C")
        assertEquals(2, node().textSelectionStart)
        assertTrue(move(true, char))
        assertEquals(3, node().textSelectionStart)
        assertEquals(right, sent())
        output("\u001b[2C")
        assertTrue(select(7)) // after the emoji, two chars of the text
        assertEquals(right.repeat(3), sent())
    }

    @Test
    fun aWrappedCommandIsOneLine() {
        val cols = view.cols
        val command = "$ echo " + "a".repeat(cols) + " end"
        output("before\r\n$command")
        assertEquals("before\n$command", node().text.toString())
        assertTrue(select(7 + 2))
        assertEquals(left.repeat(command.length - 2), sent())
    }

    @Test
    fun aSelectionInTheCommandIsCutOutOfIt() {
        output("$ echo hello world")
        assertTrue(select(7, 13))
        assertTrue(view.isSelecting)
        assertEquals(7, node().textSelectionStart)
        assertEquals(13, node().textSelectionEnd)
        assertEquals("", sent())
        assertTrue(view.performAccessibilityAction(AccessibilityNodeInfo.ACTION_CUT, null))
        assertEquals(left.repeat(5) + del.repeat(6), sent())
        assertFalse(view.isSelecting)
        // As by the reader's extended selection, and Backspace on the keyboard
        output("\r\u001b[K$ echo world")
        assertTrue(move(false, word, extend = true))
        assertEquals(12, node().textSelectionStart)
        assertEquals(7, node().textSelectionEnd)
        view.onCreateInputConnection(android.view.inputmethod.EditorInfo()).deleteSurroundingText(1, 0)
        assertEquals(del.repeat(5), sent())
    }

    @Test
    fun allOfTheScreenSelectedAndDeletedClearsTheCommandLine() {
        output("text\r\n$ echo")
        view.selectAllText()
        view.onCreateInputConnection(android.view.inputmethod.EditorInfo()).deleteSurroundingText(1, 0)
        assertEquals("\u0005\u0015", sent())
        // Output cannot be deleted: only the key itself is sent
        assertTrue(select(0, 4))
        view.onCreateInputConnection(android.view.inputmethod.EditorInfo()).deleteSurroundingText(1, 0)
        assertEquals(del, sent())
        assertFalse(view.isSelecting)
    }

    @Test
    fun aTextSetWithAChangeInTheCommandTypesTheChange() {
        output("text\r\n$ echo hello world")
        assertTrue(setText("text\n$ echo big world"))
        assertEquals(left.repeat(6) + del.repeat(5) + "big", sent())
        output("\r\u001b[K$ echo big world")
        assertFalse("the output is not the user's", setText("texts\n$ echo big world"))
        assertFalse(setText("something else"))
        assertEquals("", sent())
        // A line break would run it
        assertTrue(setText("text\n$ echo big world\nrm"))
        assertEquals(" rm", sent().replace("rm", " rm").replace("  ", " "))
    }

    @Test
    fun aFullScreenProgramsTextIsNotEdited() {
        output("\u001b[?1049h\u001b[Hhello world")
        assertFalse(setText("hello big world"))
        assertTrue(select(0, 5))
        assertTrue(view.performAccessibilityAction(AccessibilityNodeInfo.ACTION_CUT, null))
        assertEquals("", sent())
        assertTrue(select(4))
        assertEquals("the cursor is moved there too", left.repeat(7), sent())
    }

    @Test
    fun typingIsToldAsInATextFieldAndOutputIsNot() {
        output("$ ech")
        events.clear()
        output("o")
        val changed = events.single { it.eventType == AccessibilityEvent.TYPE_VIEW_TEXT_CHANGED }
        assertEquals(5, changed.fromIndex)
        assertEquals(1, changed.addedCount)
        assertEquals(0, changed.removedCount)
        assertEquals("$ ech", changed.beforeText.toString())
        val moved = events.single { it.eventType == AccessibilityEvent.TYPE_VIEW_TEXT_SELECTION_CHANGED }
        assertEquals(6, moved.fromIndex)
        assertEquals(6, moved.itemCount)
        events.clear()
        output("\b \b")
        val removed = events.single { it.eventType == AccessibilityEvent.TYPE_VIEW_TEXT_CHANGED }
        assertEquals(1, removed.removedCount)
        events.clear()
        output("\r\none\r\ntwo\r\n$ ")
        assertEquals(listOf(AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED), events.map { it.eventType })
    }

    @Test
    fun theScrollbackIsScrolled() {
        output((1..200).joinToString("\r\n") { "line $it" })
        assertTrue(AccessibilityNodeInfo.ACTION_SCROLL_BACKWARD in node().actionList.map { it.id })
        assertFalse(view.performAccessibilityAction(AccessibilityNodeInfo.ACTION_SCROLL_FORWARD, null))
        assertTrue(view.performAccessibilityAction(AccessibilityNodeInfo.ACTION_SCROLL_BACKWARD, null))
        assertTrue(view.scrollOffset > 0)
        assertFalse(node().text.toString().endsWith("line 200"))
        assertTrue(select(0))
        assertEquals("", sent())
        assertTrue(view.performAccessibilityAction(AccessibilityNodeInfo.ACTION_SCROLL_FORWARD, null))
        assertEquals(0, view.scrollOffset)
        assertTrue(node().text.toString().endsWith("line 200"))
    }

    @Test
    fun withoutASessionThereIsNothingToEdit() {
        view.session = null
        val node = node()
        assertFalse(node.isEditable)
        assertTrue(node.contentDescription.isNotEmpty())
        assertFalse(select(0))
    }
}
