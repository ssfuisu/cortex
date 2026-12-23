package org.cortex.terminal.view

import android.app.Activity
import android.content.DialogInterface
import android.os.Looper
import android.view.KeyEvent
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.widget.TextView
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.preference.ListPreference
import org.cortex.terminal.BootstrapDialog
import org.cortex.terminal.R
import org.cortex.terminal.ThemePicker
import org.cortex.terminal.databinding.ActivityMainBinding
import org.cortex.terminal.databinding.ItemSessionBinding
import org.cortex.terminal.emulator.TerminalColor
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowDialog

/**
 * The views and layouts around the terminal, made for real (on the JVM, with Robolectric): that they
 * inflate, hold what they are given and answer taps. What they look like is seen on the emulator.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class ChromeViewsTest {

    private lateinit var activity: AppCompatActivity

    @Before
    fun setUp() {
        TerminalColor.applyTheme("amoled")
        Chrome.apply(TerminalColor.SCHEMES.getValue("amoled"))
        activity = Robolectric.buildActivity(AppCompatActivity::class.java).create().get()
        activity.setTheme(R.style.Theme_Cortex)
    }

    private fun texts(view: View, into: MutableList<String> = mutableListOf()): List<String> {
        if (view is TextView) into.add(view.text.toString())
        if (view is ViewGroup) for (i in 0 until view.childCount) texts(view.getChildAt(i), into)
        return into
    }

    private fun tabRows(tabs: SessionTabsView): ViewGroup {
        val scroll = tabs.getChildAt(0) as ViewGroup
        return scroll.getChildAt(0) as ViewGroup
    }

    @Test
    fun theTabsShowOneTabForEachSession() {
        val tabs = SessionTabsView(activity)
        tabs.update(listOf(SessionTabsView.Tab("Session 1"), SessionTabsView.Tab("Session 2")), 1)
        assertEquals(2, tabRows(tabs).childCount)
        // The number and nothing else (no directory); the one on screen (2) also has the close button
        assertEquals(listOf("1"), texts(tabRows(tabs).getChildAt(0)))
        assertEquals(listOf("2", "✕"), texts(tabRows(tabs).getChildAt(1)))
        assertEquals("Session 1", tabRows(tabs).getChildAt(0).contentDescription)
        assertEquals("Session 2", tabRows(tabs).getChildAt(1).contentDescription)
    }

    @Test
    fun onlyTheTabOnScreenHasACloseButton() {
        val tabs = SessionTabsView(activity)
        tabs.update(listOf(SessionTabsView.Tab("a"), SessionTabsView.Tab("b")), 0)
        val closes = texts(tabs).count { it == "✕" }
        assertEquals(1, closes)
    }

    @Test
    fun tappingATabSelectsItAndThePlusStartsASession() {
        val tabs = SessionTabsView(activity)
        var selected = -1
        var started = 0
        tabs.onSelect = { selected = it }
        tabs.onNew = { started++ }
        tabs.update(listOf(SessionTabsView.Tab("a"), SessionTabsView.Tab("b")), 0)
        tabRows(tabs).getChildAt(1).performClick()
        assertEquals(1, selected)
        tabs.getChildAt(1).performClick() // the button after the strip
        assertEquals(1, started)
    }

    @Test
    fun theCloseButtonClosesTheTabOnScreen() {
        val tabs = SessionTabsView(activity)
        var closed = -1
        tabs.onClose = { closed = it }
        tabs.update(listOf(SessionTabsView.Tab("a"), SessionTabsView.Tab("b")), 1)
        val row = tabRows(tabs).getChildAt(1) as ViewGroup
        val close = (0 until row.childCount).map { row.getChildAt(it) }.filterIsInstance<TextView>().first { it.text == "✕" }
        close.performClick()
        assertEquals(1, closed)
    }

    @Test
    fun theTabsFollowTheSchemeWhenItChanges() {
        val tabs = SessionTabsView(activity)
        tabs.update(listOf(SessionTabsView.Tab("a")), 0)
        Chrome.apply(TerminalColor.SCHEMES.getValue("nord"))
        tabs.applyPalette()
        assertEquals(1, tabRows(tabs).childCount)
        Chrome.apply(TerminalColor.SCHEMES.getValue("amoled"))
    }

    @Test
    fun theKeysBarHasFlushRowsAndFollowsTheScheme() {
        val keys = ExtraKeysView(activity)
        assertEquals(2, keys.rowCount)
        assertEquals(0, keys.paddingLeft)
        assertEquals(0, keys.paddingTop)
        assertEquals(0, keys.paddingRight)
        assertEquals(0, keys.paddingBottom)
        val firstRow = keys.getChildAt(0) as ViewGroup
        val firstButton = firstRow.getChildAt(0)
        val lp = firstButton.layoutParams as ViewGroup.MarginLayoutParams
        assertEquals(0, lp.leftMargin)
        assertEquals(0, lp.topMargin)
        assertEquals(0, lp.rightMargin)
        assertEquals(0, lp.bottomMargin)
        Chrome.apply(TerminalColor.SCHEMES.getValue("monokai"))
        keys.applyPalette()
        assertEquals(2, keys.rowCount)
        Chrome.apply(TerminalColor.SCHEMES.getValue("amoled"))
    }

    @Test
    fun theSearchBarFollowsTheScheme() {
        val bar = TerminalSearchBar(activity)
        bar.applyPalette()
        assertNotNull(bar.background)
    }

    @Test
    fun aSessionCardInflates() {
        val binding = ItemSessionBinding.inflate(LayoutInflater.from(activity))
        // The name of the session and the button that closes it; no number box and no directory
        assertNotNull(binding.sessionLabelText)
        assertNotNull(binding.btnSessionClose)
    }

    @Test
    fun theMainScreenInflatesWithItsTabsKeysAndDrawer() {
        val binding = ActivityMainBinding.inflate(LayoutInflater.from(activity))
        assertNotNull(binding.sessionTabs)
        assertNotNull(binding.terminalView)
        assertNotNull(binding.extraKeysView)
        assertNotNull(binding.btnDrawerNewSession)
        assertNotNull(binding.btnDrawerSettings)
    }

    @Test
    fun theFirstStartDialogShowsTheProgress() {
        val dialog = BootstrapDialog(activity)
        dialog.show()
        assertTrue(dialog.isShowing)
        dialog.isIndeterminate = false
        dialog.progress = 42
        assertEquals(42, dialog.progress)
        dialog.dismiss()
    }

    @Test
    fun theSchemePickerListsEverySchemeAndChoosesOne() {
        val pref = ListPreference(activity).apply {
            title = "Color scheme"
            entries = TerminalColor.SCHEMES.values.map { it.displayName }.toTypedArray()
            entryValues = TerminalColor.SCHEMES.keys.toTypedArray()
            value = "amoled"
        }
        ThemePicker.show(activity as Activity, pref)
        val dialog = ShadowDialog.getLatestDialog() as AlertDialog
        assertEquals(TerminalColor.SCHEMES.size, dialog.listView.adapter.count)
        assertNotNull(dialog.listView.adapter.getView(3, null, dialog.listView))
    }

    @Test
    fun aDialogIsInTheInterfacesColors() {
        val dialog = AlertDialog.Builder(activity)
            .setTitle("Title")
            .setMessage("Message")
            .setPositiveButton("OK", null)
            .setNegativeButton("Cancel", null)
            .showInChrome()
        shadowOf(Looper.getMainLooper()).idle()
        assertTrue(dialog.isShowing)
        val p = Chrome.palette
        assertEquals(p.textDim, dialog.findViewById<TextView>(android.R.id.message)!!.currentTextColor)
        assertEquals(p.text, dialog.findViewById<TextView>(androidx.appcompat.R.id.alertTitle)!!.currentTextColor)
        assertEquals(p.accent, dialog.getButton(DialogInterface.BUTTON_POSITIVE).currentTextColor)
        assertEquals(p.accent, dialog.getButton(DialogInterface.BUTTON_NEGATIVE).currentTextColor)
        dialog.dismiss()
    }

    @Test
    fun theUpdateDownloadViewHasNoCardOfItsOwn() {
        // The dialog is the card (#33): the view in it has no background of its own
        val view = LayoutInflater.from(activity).inflate(R.layout.dialog_update_download, null)
        assertEquals(null, view.background)
        assertNotNull(view.findViewById<View>(R.id.downloadProgressBar))
    }

    @Test
    fun theKeyboardSeesALineWithSomethingToDelete() {
        // A held backspace repeats only while the keyboard sees text before the cursor (#32)
        val view = TerminalView(activity)
        val info = EditorInfo()
        val ic = view.onCreateInputConnection(info)
        assertEquals(IME_SPACES, info.initialSelStart)
        assertEquals(IME_SPACES, info.initialSelEnd)
        // The first of many is a comma, so that no keyboard takes the next word for the start of a sentence (#122)
        assertEquals("," + " ".repeat(99), ic.getTextBeforeCursor(100, 0).toString())
        assertEquals(0, ic.getCursorCapsMode(android.text.TextUtils.CAP_MODE_SENTENCES))
        assertEquals("", ic.getTextAfterCursor(100, 0).toString())
        // Deleting one (nothing to send to without a session) leaves the rest for the next repeat, and
        // the cursor one back, where the keyboard counts it (#93)
        assertTrue(ic.beginBatchEdit())
        assertTrue(ic.deleteSurroundingText(1, 0))
        assertFalse(ic.endBatchEdit())
        assertEquals(" ", ic.getTextBeforeCursor(1, 0).toString())
        val around = ic.getSurroundingText(10, 10, 0)!!
        assertEquals("," + " ".repeat(9), around.text.toString())
        assertEquals(10, around.selectionStart)
        assertEquals(IME_SPACES - 1 - 10, around.offset)
    }

    @Test
    fun theKeyboardsOwnSelectAllCopyAndPasteButtonsAreAnswered() {
        // WM Keyboard's buttons did nothing (#32): they come as the system's context menu actions
        val view = TerminalView(activity)
        val ic = view.onCreateInputConnection(EditorInfo())
        assertFalse("nothing to copy without a selection", ic.performContextMenuAction(android.R.id.copy))
        assertFalse(view.isSelecting)
        assertTrue(ic.performContextMenuAction(android.R.id.selectAll))
        assertTrue("Select all selects", view.isSelecting)
        assertTrue(ic.performContextMenuAction(android.R.id.paste))
        assertTrue(ic.performContextMenuAction(android.R.id.pasteAsPlainText))
        assertFalse("another action is not ours", ic.performContextMenuAction(android.R.id.startSelectingText))
        // Cut is a copy and then what delete does: the selection is gone (nothing on screen to copy without a session)
        view.selectAllText()
        assertFalse(ic.performContextMenuAction(android.R.id.cut))
        assertFalse(view.isSelecting)
    }

    @Test
    fun theClipboardKeysCopyAndPaste() {
        val view = TerminalView(activity)
        view.selectAllText()
        assertTrue(view.isSelecting)
        assertTrue(view.onKeyDown(KeyEvent.KEYCODE_COPY, KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_COPY)))
        assertFalse("copy leaves the selection (nothing on screen to copy without a session)", view.isSelecting)
        assertTrue(view.onKeyDown(KeyEvent.KEYCODE_PASTE, KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_PASTE)))
        view.selectAllText()
        assertTrue(view.onKeyDown(KeyEvent.KEYCODE_CUT, KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_CUT)))
        assertFalse(view.isSelecting)
    }

    @Test
    fun aHardwareKeyboardsClipboardShortcutsAreAnswered() {
        val V = KeyEvent.KEYCODE_V
        val C = KeyEvent.KEYCODE_C
        val INS = KeyEvent.KEYCODE_INSERT
        // Paste: Ctrl+Shift+V, Ctrl+Alt+V (Termux's), Shift+Insert
        assertEquals(ClipboardShortcut.PASTE, clipboardShortcut(V, ctrl = true, shift = true, alt = false))
        assertEquals(ClipboardShortcut.PASTE, clipboardShortcut(V, ctrl = true, shift = false, alt = true))
        assertEquals(ClipboardShortcut.PASTE, clipboardShortcut(INS, ctrl = false, shift = true, alt = false))
        // Copy: Ctrl+Shift+C, Ctrl+Insert
        assertEquals(ClipboardShortcut.COPY, clipboardShortcut(C, ctrl = true, shift = true, alt = false))
        assertEquals(ClipboardShortcut.COPY, clipboardShortcut(INS, ctrl = true, shift = false, alt = false))
        // Not shortcuts: Ctrl+V and Ctrl+C alone are the program's, and so are plain V and Insert
        assertEquals(null, clipboardShortcut(V, ctrl = true, shift = false, alt = false))
        assertEquals(null, clipboardShortcut(C, ctrl = true, shift = false, alt = false))
        assertEquals(null, clipboardShortcut(V, ctrl = false, shift = false, alt = false))
        assertEquals(null, clipboardShortcut(V, ctrl = false, shift = true, alt = false))
        assertEquals(null, clipboardShortcut(INS, ctrl = false, shift = false, alt = false))
        assertEquals(null, clipboardShortcut(KeyEvent.KEYCODE_A, ctrl = true, shift = true, alt = false))

        // In the view: the shortcut is taken, and copy only when there is a selection
        val view = TerminalView(activity)
        val ctrlShift = KeyEvent.META_CTRL_ON or KeyEvent.META_SHIFT_ON
        fun key(code: Int, meta: Int) = KeyEvent(0L, 0L, KeyEvent.ACTION_DOWN, code, 0, meta)
        assertTrue(view.onKeyDown(V, key(V, ctrlShift)))
        view.selectAllText()
        assertTrue(view.onKeyDown(C, key(C, ctrlShift)))
        assertFalse("Ctrl+Shift+C copies the selection and leaves it", view.isSelecting)
        view.selectAllText()
        assertTrue(view.onKeyDown(INS, key(INS, KeyEvent.META_CTRL_ON)))
        assertFalse("Ctrl+Insert copies the selection and leaves it", view.isSelecting)
        // A held key repeats: the repeats are taken, and do not copy or paste again
        val repeat = KeyEvent(0L, 0L, KeyEvent.ACTION_DOWN, V, 1, ctrlShift)
        assertTrue(view.onKeyDown(V, repeat))
        view.selectAllText()
        assertTrue(view.onKeyDown(C, KeyEvent(0L, 0L, KeyEvent.ACTION_DOWN, C, 1, ctrlShift)))
        assertTrue("a repeat of the copy key does not copy", view.isSelecting)
    }

    @Test
    fun aHardwareKeyboardsModifiersAreKeptForTheTerminal() {
        // #47: the character of Ctrl+C is looked up without Ctrl (Android has none for it), then Ctrl is
        // added as the terminal does; the left Alt is Meta, the right one (AltGr) types characters
        val ctrl = KeyEvent.META_CTRL_ON or KeyEvent.META_CTRL_LEFT_ON
        val shift = KeyEvent.META_SHIFT_ON or KeyEvent.META_SHIFT_LEFT_ON
        val leftAlt = KeyEvent.META_ALT_ON or KeyEvent.META_ALT_LEFT_ON
        val rightAlt = KeyEvent.META_ALT_ON or KeyEvent.META_ALT_RIGHT_ON
        assertEquals(0, charMetaState(ctrl))
        assertEquals(shift, charMetaState(ctrl or shift))
        assertEquals(0, charMetaState(leftAlt))
        assertEquals("AltGr stays for the character", rightAlt, charMetaState(rightAlt))
        assertTrue(isMetaAlt(leftAlt))
        assertFalse(isMetaAlt(rightAlt))
        assertFalse(isMetaAlt(0))
    }

    @Test
    fun deleteOverASelectionTakesTheSelectionAway() {
        val view = TerminalView(activity)
        val ic = view.onCreateInputConnection(EditorInfo())
        view.selectAllText()
        assertTrue(ic.deleteSurroundingText(1, 0))
        assertFalse(view.isSelecting)
        view.selectAllText()
        assertTrue(ic.commitText("", 1))
        assertFalse(view.isSelecting)
        view.selectAllText()
        // (Without a session there is nothing to send the key to: what it returns is not the point)
        ic.sendKeyEvent(KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_DEL))
        assertFalse(view.isSelecting)
    }

    @Test
    fun theCursorIsInASelectionOnItsRowsAndBetweenItsEnds() {
        // From row 2, column 5 to row 4, column 3 (rows of the scrollback are negative)
        val norm = intArrayOf(2, 5, 4, 3)
        assertTrue(selectionHoldsCell(norm, 3, 0))
        assertTrue(selectionHoldsCell(norm, 3, 79))
        assertTrue(selectionHoldsCell(norm, 2, 5))
        assertFalse(selectionHoldsCell(norm, 2, 4))
        assertTrue(selectionHoldsCell(norm, 4, 3))
        assertFalse(selectionHoldsCell(norm, 4, 4))
        assertFalse(selectionHoldsCell(norm, 1, 40))
        assertFalse(selectionHoldsCell(norm, 5, 0))
        // All of it, as Select all does: from the first row of the scrollback to the last of the screen
        assertTrue(selectionHoldsCell(intArrayOf(-300, 0, 23, 79), 12, 6))
        // One cell
        assertTrue(selectionHoldsCell(intArrayOf(7, 2, 7, 2), 7, 2))
        assertFalse(selectionHoldsCell(intArrayOf(7, 2, 7, 2), 7, 3))
    }
}
