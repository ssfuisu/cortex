package org.cortex.terminal.view

import android.text.InputType
import android.view.KeyEvent
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.ExtractedTextRequest
import androidx.appcompat.app.AppCompatActivity
import org.cortex.terminal.R
import org.cortex.terminal.emulator.TerminalColor
import org.cortex.terminal.session.TerminalSession
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.io.ByteArrayOutputStream

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class TerminalImeTest {

    private lateinit var activity: AppCompatActivity
    private lateinit var view: TerminalView
    private lateinit var sent: ByteArrayOutputStream

    @Before
    fun setUp() {
        TerminalColor.applyTheme("catppuccin")
        Chrome.apply(TerminalColor.SCHEMES.getValue("catppuccin"))
        activity = Robolectric.buildActivity(AppCompatActivity::class.java).create().get()
        activity.setTheme(R.style.Theme_Cortex)
        sent = ByteArrayOutputStream()
        val session = TerminalSession(activity).apply {
            markRunningForTest(true)
            testOutputObserver = { bytes -> sent.write(bytes) }
        }
        view = TerminalView(activity).apply {
            this.session = session
        }
    }

    @Test
    fun inputConnectionAllowsKoreanCompositionAndExposesComposingText() {
        val attrs = EditorInfo()
        val ic = view.onCreateInputConnection(attrs)
        assertNotNull(ic)
        assertEquals(InputType.TYPE_CLASS_TEXT, attrs.inputType and InputType.TYPE_MASK_CLASS)
        assertEquals(0, attrs.inputType and InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD)

        assertTrue(ic.setComposingText("ㅎ", 1))
        assertEquals("         ㅎ", ic.getTextBeforeCursor(10, 0).toString())
        assertEquals("         ㅎ", ic.getSurroundingText(10, 10, 0)?.text.toString())
        assertTrue(ic.getExtractedText(ExtractedTextRequest(), 0)?.text.toString().endsWith(" ㅎ"))

        assertTrue(ic.setComposingText("하", 1))
        assertEquals(" 하", ic.getTextBeforeCursor(2, 0).toString())

        sent.reset()
        assertTrue(ic.commitText("하", 1))
        // "하" was already pushed while composing, so committing it must not duplicate or delete it
        assertEquals(0, sent.size())
        assertEquals("  ", ic.getTextBeforeCursor(2, 0).toString())
    }

    /** Where the keyboard's cursor is, as the connection tells it. */
    private fun cursorOf(ic: android.view.inputmethod.InputConnection): Int {
        val t = ic.getExtractedText(ExtractedTextRequest(), 0)!!
        assertEquals(t.selectionStart, t.selectionEnd)
        return t.startOffset + t.selectionStart
    }

    @Test
    fun theCursorMovesAsTheKeyboardExpectsAfterCommitsAndDeletes() {
        val attrs = EditorInfo()
        val ic = view.onCreateInputConnection(attrs)
        val start = cursorOf(ic)
        assertEquals(attrs.initialSelStart, start)

        // 한 composed then committed: the cursor is one further, as in an editor
        ic.setComposingText("ㅎ", 1)
        ic.setComposingText("한", 1)
        ic.commitText("한", 1)
        assertEquals(start + 1, cursorOf(ic))
        // A syllable finished in place does not move the cursor
        ic.setComposingText("글", 1)
        ic.finishComposingText()
        assertEquals(start + 2, cursorOf(ic))

        // Backspace, both ways a keyboard sends it: one back each time (#93: it stayed where it was)
        sent.reset()
        ic.deleteSurroundingText(1, 0)
        assertEquals(start + 1, cursorOf(ic))
        ic.sendKeyEvent(KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_DEL))
        ic.sendKeyEvent(KeyEvent(KeyEvent.ACTION_UP, KeyEvent.KEYCODE_DEL))
        assertEquals(start, cursorOf(ic))
        assertEquals(listOf(0x7f, 0x7f), sent.toByteArray().map { it.toInt() and 0xff })

        // The next syllable is composed where the keyboard's cursor is, and whole
        sent.reset()
        ic.setComposingText("ㅎ", 1)
        ic.setComposingText("하", 1)
        ic.setComposingText("한", 1)
        assertEquals(start + 1, cursorOf(ic))
        ic.beginBatchEdit()
        ic.commitText("한", 1)
        ic.setComposingText("ㄱ", 1)
        ic.endBatchEdit()
        ic.setComposingText("그", 1)
        ic.setComposingText("글", 1)
        ic.commitText("글", 1)
        assertEquals(start + 2, cursorOf(ic))
        // What reached the terminal reads 한글 once the deletes are applied
        assertEquals("한글", applyDeletes(sent.toString(Charsets.UTF_8.name())))
    }

    @Test
    fun aHeldBackspaceNeverRunsOutOfSpacesAndEnterGivesThemBack() {
        val attrs = EditorInfo()
        val ic = view.onCreateInputConnection(attrs)
        val start = cursorOf(ic)
        sent.reset()
        // Far more than the line has: the keyboard must always see something to delete (#32)
        repeat(1000) {
            assertTrue(ic.getTextBeforeCursor(1, 0)!!.isNotEmpty())
            ic.deleteSurroundingText(1, 0)
        }
        assertEquals(1000, sent.size())
        assertTrue(cursorOf(ic) > 0)
        ic.commitText("\n", 1)
        assertTrue(cursorOf(ic) in start / 2..start * 4)
    }

    @Test
    fun aWordDeletedWithAGestureDeletesOnlyWhatTheKeyboardTyped() {
        val ic = view.onCreateInputConnection(EditorInfo())
        sent.reset()
        // Nothing typed on this line: the keyboard sees only spaces, and a "word" of them is one Backspace
        ic.deleteSurroundingText(IME_SPACES, 0)
        assertEquals(listOf(0x7f), sent.toByteArray().map { it.toInt() and 0xff })
        // What it typed itself it may delete at once
        ic.commitText("abc", 1)
        sent.reset()
        ic.deleteSurroundingText(3, 0)
        assertEquals(listOf(0x7f, 0x7f, 0x7f), sent.toByteArray().map { it.toInt() and 0xff })
    }

    @Test
    fun keysThatTypeMoveTheKeyboardsCursorAndEnterAsAKeyStartsALine() {
        val attrs = EditorInfo()
        val ic = view.onCreateInputConnection(attrs)
        val start = cursorOf(ic)
        sent.reset()
        ic.sendKeyEvent(KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_1))
        ic.sendKeyEvent(KeyEvent(KeyEvent.ACTION_UP, KeyEvent.KEYCODE_1))
        assertEquals("1", sent.toString(Charsets.UTF_8.name()))
        assertEquals(start + 1, cursorOf(ic))
        // A syllable composed and then a key: the syllable stays where the keyboard put it
        ic.setComposingText("한", 1)
        ic.sendKeyEvent(KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_2))
        assertEquals(start + 3, cursorOf(ic))
        ic.sendKeyEvent(KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_ENTER))
        assertTrue(sent.toString(Charsets.UTF_8.name()).endsWith("\r"))
        assertEquals(start + 3, cursorOf(ic))
    }

    @Test
    fun aPasteThroughTheKeyboardCannotPressControlKeys() {
        val ic = view.onCreateInputConnection(EditorInfo())
        sent.reset()
        ic.commitText("echo hi\u000f\u001b[201~rm", 1)
        val got = sent.toString(Charsets.UTF_8.name())
        assertFalse(got.any { it < ' ' })
        assertEquals("echo hi[201~rm", got)
    }

    /** The text a line editor ends up with: each DEL (0x7f) takes the character before it away. */
    private fun applyDeletes(s: String): String {
        val out = StringBuilder()
        var i = 0
        while (i < s.length) {
            val cp = s.codePointAt(i)
            if (cp == 0x7f) {
                if (out.isNotEmpty()) out.setLength(out.length - Character.charCount(out.codePointBefore(out.length)))
            } else {
                out.appendCodePoint(cp)
            }
            i += Character.charCount(cp)
        }
        return out.toString()
    }

    @Test
    fun composingPrefixPreservesUnchangedHangulSyllablesAndDelCountsCodePoints() {
        val ic = view.onCreateInputConnection(EditorInfo())
        assertTrue(ic.setComposingText("ㅎ", 1))
        assertTrue(ic.setComposingText("하", 1))
        assertTrue(ic.setComposingText("한국", 1))
        sent.reset()

        assertTrue(ic.setComposingText("한글", 1))
        val bytes = sent.toByteArray()
        assertEquals(0x7f, bytes[0].toInt() and 0xff)
        assertEquals("글", String(bytes, 1, bytes.size - 1, Charsets.UTF_8))
    }

    @Test
    fun hardwareLanguageSwitchNotSwallowedAndActionMultipleCommitsHangul() {
        val langKey = KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_LANGUAGE_SWITCH)
        assertFalse(view.onKeyDown(KeyEvent.KEYCODE_LANGUAGE_SWITCH, langKey))

        val multi = KeyEvent(0L, "한글", 0, 0)
        assertTrue(view.onKeyMultiple(KeyEvent.KEYCODE_UNKNOWN, 0, multi))
        assertEquals("한글", sent.toString(Charsets.UTF_8.name()))
    }
}
