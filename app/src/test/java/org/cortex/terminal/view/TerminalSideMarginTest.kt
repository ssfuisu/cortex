package org.cortex.terminal.view

import android.graphics.Bitmap
import android.graphics.Canvas
import android.os.SystemClock
import android.view.MotionEvent
import android.view.View
import androidx.appcompat.app.AppCompatActivity
import org.cortex.terminal.R
import org.cortex.terminal.emulator.TerminalColor
import org.cortex.terminal.session.TerminalSession
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode
import java.io.ByteArrayOutputStream

/** The space at the left and right edge of the terminal (#120). */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
@GraphicsMode(GraphicsMode.Mode.NATIVE)
class TerminalSideMarginTest {

    private lateinit var view: TerminalView
    private lateinit var session: TerminalSession
    private val sent = ByteArrayOutputStream()

    @Before
    fun setUp() {
        TerminalColor.applyTheme("catppuccin")
        Chrome.apply(TerminalColor.SCHEMES.getValue("catppuccin"))
        val activity = Robolectric.buildActivity(AppCompatActivity::class.java).create().get()
        activity.setTheme(R.style.Theme_Cortex)
        session = TerminalSession(activity).apply {
            markRunningForTest(true)
            testOutputObserver = { bytes -> sent.write(bytes) }
        }
        view = TerminalView(activity)
        view.session = session
        view.setTerminalTextSize(12f)
        view.measure(
            View.MeasureSpec.makeMeasureSpec(WIDTH, View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(HEIGHT, View.MeasureSpec.EXACTLY)
        )
        view.layout(0, 0, WIDTH, HEIGHT)
    }

    private fun output(s: String) {
        val b = s.toByteArray()
        session.emulator.processInput(b, 0, b.size)
    }

    private fun tap(x: Float, y: Float) {
        val t = SystemClock.uptimeMillis()
        for (action in listOf(MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP)) {
            MotionEvent.obtain(t, t + 10, action, x, y, 0).let {
                view.dispatchTouchEvent(it)
                it.recycle()
            }
        }
    }

    /** The first and the last column of pixels that are not the background. */
    private fun inked(): Pair<Int, Int> {
        val bitmap = Bitmap.createBitmap(WIDTH, HEIGHT, Bitmap.Config.ARGB_8888)
        view.draw(Canvas(bitmap))
        val columns = (0 until WIDTH).filter { x -> (0 until view.charHeight.toInt()).any { y -> bitmap.getPixel(x, y) != TerminalColor.DEFAULT_BG } }
        return columns.first() to columns.last()
    }

    @Test
    fun theLinesKeepOffTheEdges() {
        assertEquals("without a margin the text begins at the edge", 0f, view.textLeft)
        val widest = view.cols
        view.sideMarginDp = 24f
        val margin = 24 * view.resources.displayMetrics.density
        assertTrue(view.cols < widest)
        assertEquals(view.cols, session.emulator.buffer.cols)
        assertTrue(view.textLeft >= margin.toInt())
        assertTrue(WIDTH - (view.textLeft + view.cols * view.charWidth) >= margin.toInt())
        // Not a column less than there is room for
        assertTrue((view.cols + 1) * view.charWidth > WIDTH - 2 * margin.toInt())

        // A full line of blocks, with the cursor hidden, is drawn between the margins
        output("\u001b[?25l\u001b[7m" + " ".repeat(view.cols))
        val (first, last) = inked()
        assertEquals(view.textLeft.toInt().toFloat(), first.toFloat(), 1f)
        assertEquals(view.textLeft + view.cols * view.charWidth, last.toFloat(), 2f)
        view.sideMarginDp = 0f
        assertEquals(widest, view.cols)
        assertEquals(0f, view.textLeft)
    }

    @Test
    fun aTouchIsOnTheCellThatIsDrawnThere() {
        view.sideMarginDp = 32f
        output("\u001b[?1000h\u001b[?1006h")
        val y = view.charHeight * 2.5f
        tap(view.textLeft + 5.5f * view.charWidth, y)
        assertTrue(sent.toString("UTF-8"), sent.toString("UTF-8").contains("<0;6;3M"))
        // In the margin it is on the first or the last cell of the line
        sent.reset()
        tap(1f, y)
        assertTrue(sent.toString("UTF-8"), sent.toString("UTF-8").contains("<0;1;3M"))
        sent.reset()
        tap(WIDTH - 1f, y)
        assertTrue(sent.toString("UTF-8"), sent.toString("UTF-8").contains("<0;${view.cols};3M"))
    }

    @Test
    fun aNarrowWindowKeepsItsColumns() {
        assertEquals(20, sideMargin(width = 1000, wanted = 20f, charWidth = 10f))
        assertEquals(0, sideMargin(width = 1000, wanted = 0f, charWidth = 10f))
        assertEquals(10, sideMargin(width = 120, wanted = 40f, charWidth = 10f))
        assertEquals(0, sideMargin(width = 80, wanted = 40f, charWidth = 10f))
    }

    private companion object {
        const val WIDTH = 1080
        const val HEIGHT = 1600
    }
}
