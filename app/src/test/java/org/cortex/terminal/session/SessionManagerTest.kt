package org.cortex.terminal.session

import androidx.test.core.app.ApplicationProvider
import org.junit.Assert.assertEquals
import org.junit.Assert.assertSame
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import android.os.Looper

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class SessionManagerTest {

    private val context = ApplicationProvider.getApplicationContext<android.content.Context>()

    private fun managerWith(count: Int): Pair<SessionManager, List<TerminalSession>> {
        val m = SessionManager(context)
        val sessions = List(count) { TerminalSession(context) }
        m.sessions.addAll(sessions)
        return Pair(m, sessions)
    }

    @Test
    fun closingASessionBeforeTheOneOnScreenKeepsTheOneOnScreen() {
        val (m, s) = managerWith(3)
        m.switchTo(1)
        m.removeSession(s[0])
        assertSame(s[1], m.currentSession)
        assertEquals(0, m.currentSessionIndex)
    }

    @Test
    fun closingTheSessionOnScreenShowsTheNextOneOrTheLast() {
        val (m, s) = managerWith(3)
        m.switchTo(1)
        m.removeSession(s[1])
        assertSame(s[2], m.currentSession)
        m.removeSession(s[2])
        assertSame(s[0], m.currentSession)
    }

    @Test
    fun closingASessionAfterTheOneOnScreenChangesNothing() {
        val (m, s) = managerWith(3)
        m.switchTo(1)
        m.removeSession(s[2])
        assertSame(s[1], m.currentSession)
    }

    @Test
    fun aSessionClosedFromAnotherThreadIsRemovedOnTheMainThread() {
        val (m, s) = managerWith(2)
        m.switchTo(0)
        val t = Thread { m.removeSession(s[1]) }
        t.start()
        t.join()
        // Not yet: the change waits for the main thread
        assertEquals(2, m.sessions.size)
        shadowOf(Looper.getMainLooper()).idle()
        assertEquals(1, m.sessions.size)
        assertSame(s[0], m.currentSession)
    }
}
