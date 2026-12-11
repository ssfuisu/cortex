package org.cortex.terminal.service

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.FileObserver
import android.os.Process
import android.os.SystemClock
import android.util.Log
import org.cortex.terminal.LocaleHelper
import org.cortex.terminal.R
import org.cortex.terminal.api.ApiServer
import java.io.File
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.Socket
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.TimeUnit

/**
 * A notification while a program in Cortex serves web pages (npm run dev, python3 -m http.server,
 * jupyter...), to open them in the browser or copy their address; it goes when the server does.
 *
 * The hook reports each listen() in run/cortex/listening/PORT ("PID NAME"). Programs that do not
 * go through the C library (Go) are found in /proc/net/tcp, as long as Android lets the app read
 * it. A port counts once it answers HTTP, so that SSH, databases and the like stay quiet.
 */
class LocalServers(private val context: Context, private val root: File) {
    private val dir = File(root, "run/cortex/listening")
    private var executor: ScheduledExecutorService? = null
    private var observer: FileObserver? = null

    /** A port reported or found that has not answered HTTP yet; asked again less and less often. */
    private class Pending(val program: String?, val since: Long, var nextCheck: Long, var attempts: Int = 0)

    private val pending = mutableMapOf<Int, Pending>()
    // Shown: port to program
    private val shown = mutableMapOf<Int, String?>()
    // Ports that did not answer HTTP within a minute (SSH, databases...): left alone until they close
    private val ignored = mutableSetOf<Int>()
    // Listening ports found in /proc/net when the watch began (or that stopped answering since):
    // not new, null before the first look
    private var known: Set<Int>? = null

    // Set by stop(): a look still under way then shows nothing more and clears up after itself.
    // The tables above belong to the watch's thread; stop() only touches them once it has ended.
    @Volatile
    private var stopped = false
    private val clearLock = Any()

    @Synchronized
    fun start() {
        if (executor != null) return
        stopped = false
        executor = Executors.newSingleThreadScheduledExecutor { r ->
            Thread(r, "Cortex-LocalServers").apply { isDaemon = true }
        }
        scheduleNext(1)
    }

    // The next look: soon while there is something to follow (or /proc/net can be read, where servers
    // the hook does not see are found), seldom when there is nothing: the hook's reports wake the
    // watch by themselves (FileObserver), and every look is a wake-up of the phone
    private fun scheduleNext(delaySeconds: Long) {
        val running = executor ?: return
        try {
            // One look is scheduled at a time: a new one replaces it (a port that was just reported
            // is looked at again in a few seconds, not when the idle look comes)
            nextLook?.cancel(false)
            nextLook = running.schedule({
                safely { poll() }
                if (stopped) clearAll() else scheduleNext(nextDelaySeconds())
            }, delaySeconds, TimeUnit.SECONDS)
        } catch (_: java.util.concurrent.RejectedExecutionException) {
        }
    }

    @Volatile
    private var nextLook: java.util.concurrent.ScheduledFuture<*>? = null

    private fun nextDelaySeconds(): Long =
        if (pending.isNotEmpty() || shown.isNotEmpty() || SystemClock.elapsedRealtime() >= procRetryAt) POLL_SECONDS
        else IDLE_POLL_SECONDS

    @Synchronized
    fun stop() {
        stopped = true
        observer?.stopWatching()
        observer = null
        val running = executor
        executor = null
        running?.shutdownNow()
        // A look that is under way ends within its timeouts; if it is still going, it clears up
        // when it ends (its notifications included), so the tables are never used by two threads
        val ended = try {
            running?.awaitTermination(1, TimeUnit.SECONDS) ?: true
        } catch (_: InterruptedException) {
            false
        }
        if (ended) clearAll()
    }

    private fun clearAll() {
        synchronized(clearLock) {
            val nm = context.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
            for (port in shown.keys.toList()) nm.cancel(TAG, port)
            shown.clear()
            pending.clear()
            ignored.clear()
            known = null
        }
    }

    private fun safely(block: () -> Unit) {
        try {
            block()
        } catch (e: Exception) {
            Log.w(TAG, "Looking for servers failed: ${e.message}")
        }
    }

    @Suppress("DEPRECATION") // FileObserver(File) needs API 29
    private fun watch() {
        if (observer != null) return
        if (!dir.isDirectory) {
            // Not before Ubuntu is unpacked
            if (!File(root, "usr").isDirectory || !dir.mkdirs()) return
        }
        observer = object : FileObserver(dir.path, FileObserver.CLOSE_WRITE or FileObserver.MOVED_TO) {
            override fun onEvent(event: Int, path: String?) {
                val port = path?.toIntOrNull() ?: return
                try {
                    executor?.execute {
                        safely { reported(port) }
                        if (stopped) clearAll()
                    }
                } catch (_: java.util.concurrent.RejectedExecutionException) {
                }
            }
        }.also { it.startWatching() }
    }

    // A new listen(): also a new server on a port that was left alone
    private fun reported(port: Int) {
        if (stopped) return
        if (port in shown || port == ApiServer.port || !ServerPorts.mayServeWebPages(port, ephemeralLow)) return
        ignored.remove(port)
        val program = readReport(File(dir, port.toString()))?.second
        addPending(port, program)
        check(port)
        // Not answering yet: the next look is soon, whatever the idle one was waiting for
        if (pending.isNotEmpty()) scheduleNext(POLL_SECONDS)
    }

    private fun addPending(port: Int, program: String?) {
        val now = SystemClock.elapsedRealtime()
        pending[port] = Pending(program, now, now)
    }

    private fun poll() {
        watch()
        // The listening ports from /proc/net when Android lets the app read it: then servers are
        // never connected to just to see whether they are still there (sshd would log each time)
        val listening = procListening()
        stopShowing(shown.keys.filter { if (listening != null) it !in listening else !accepts(it) })
        // Reports that were missed (or of servers that ended)
        dir.listFiles()?.forEach { file ->
            val port = file.name.toIntOrNull() ?: return@forEach
            val report = readReport(file)
            if (report == null || !File("/proc/${report.first}").exists()) {
                file.delete()
            } else if (port !in shown && port !in pending && port !in ignored && ServerPorts.mayServeWebPages(port, ephemeralLow)) {
                addPending(port, report.second)
            }
        }
        // A port left alone is looked at again when it is reported anew, or once its server closed
        if (listening != null) ignored.retainAll(listening)
        else ignored.retainAll { File(dir, it.toString()).exists() }
        // Programs the hook does not see
        listening?.let { ports ->
            val before = known
            known = if (before == null) ports else before.intersect(ports) + shown.keys
            if (before != null) {
                for (port in ports - before - shown.keys - pending.keys - ignored) {
                    if (port != ApiServer.port && ServerPorts.mayServeWebPages(port, ephemeralLow)) addPending(port, null)
                }
            }
        }
        for (port in pending.keys.toList()) check(port)
    }

    // Shows the port once it answers HTTP: asked at once, then after 3, 6, 12... seconds; left
    // alone after a minute
    private fun check(port: Int) {
        val p = pending[port] ?: return
        val now = SystemClock.elapsedRealtime()
        if (now < p.nextCheck) return
        if (answersHttp(port)) {
            pending.remove(port)
            shown[port] = p.program
            show(port, p.program)
        } else if (now - p.since > GIVE_UP_MS) {
            pending.remove(port)
            ignored += port
        } else {
            p.attempts++
            p.nextCheck = now + (POLL_SECONDS * 1000L shl (p.attempts - 1).coerceAtMost(5))
        }
    }

    private fun stopShowing(ports: List<Int>) {
        if (ports.isEmpty()) return
        val nm = context.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        for (port in ports) {
            shown.remove(port)
            nm.cancel(TAG, port)
            File(dir, port.toString()).delete()
        }
    }

    private fun readReport(file: File): Pair<Int, String?>? = try {
        ServerPorts.parseReport(file.readText())
    } catch (e: Exception) {
        null
    }

    // The kernel's range for the ports it picks itself: ports in it are not asked for web pages
    // (the hook does not report them either)
    private val ephemeralLow: Int by lazy {
        ServerPorts.ephemeralLow(
            try {
                File("/proc/sys/net/ipv4/ip_local_port_range").readText()
            } catch (e: Exception) {
                null
            }
        )
    }

    // When /proc/net may be asked again (Android 10 and newer refuse it, and every refusal is a line
    // in the system log and a wake-up for nothing)
    private var procRetryAt = 0L

    private fun procListening(): Set<Int>? {
        if (SystemClock.elapsedRealtime() < procRetryAt) return null
        val uids = setOf(Process.myUid())
        var any = false
        val ports = mutableSetOf<Int>()
        for (name in listOf("/proc/net/tcp", "/proc/net/tcp6")) {
            val text = try {
                File(name).readText()
            } catch (e: Exception) {
                continue // Android 10 and newer may not let apps read it
            }
            any = true
            ports += ServerPorts.parseProcNetListening(text, uids)
        }
        if (!any) {
            procRetryAt = SystemClock.elapsedRealtime() + PROC_RETRY_MS
            return null
        }
        // Only a list that has cortex-api's own port shows the app's sockets
        val api = ApiServer.port
        return if (api == null || api in ports) ports else null
    }

    private fun accepts(port: Int): Boolean = LOOPBACKS.any { address ->
        try {
            Socket().use { it.connect(InetSocketAddress(address, port), CONNECT_TIMEOUT_MS) }
            true
        } catch (e: Exception) {
            false
        }
    }

    private fun answersHttp(port: Int): Boolean = LOOPBACKS.any { address ->
        try {
            Socket().use { socket ->
                socket.connect(InetSocketAddress(address, port), CONNECT_TIMEOUT_MS)
                socket.soTimeout = READ_TIMEOUT_MS
                socket.getOutputStream().write("HEAD / HTTP/1.0\r\nHost: localhost:$port\r\n\r\n".toByteArray())
                val buf = ByteArray(8)
                var n = 0
                while (n < buf.size) {
                    val r = socket.getInputStream().read(buf, n, buf.size - n)
                    if (r < 0) break
                    n += r
                }
                ServerPorts.isHttpResponse(String(buf, 0, n, Charsets.ISO_8859_1))
            }
        } catch (e: Exception) {
            false
        }
    }

    private fun show(port: Int, program: String?) {
        if (stopped) return
        val nm = context.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        val lc = LocaleHelper.wrap(context)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            nm.createNotificationChannel(
                NotificationChannel(CHANNEL_ID, lc.getString(R.string.servers_channel_name), NotificationManager.IMPORTANCE_LOW).apply {
                    description = lc.getString(R.string.servers_channel_description)
                    setShowBadge(false)
                }
            )
        }
        val url = "http://localhost:$port/"
        val flags = PendingIntent.FLAG_UPDATE_CURRENT or (if (Build.VERSION.SDK_INT >= 23) PendingIntent.FLAG_IMMUTABLE else 0)
        val open = PendingIntent.getActivity(
            context, port,
            Intent(Intent.ACTION_VIEW, Uri.parse(url)).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
            flags
        )
        val copy = PendingIntent.getService(
            context, port,
            Intent(context, CortexService::class.java).setAction(CortexService.ACTION_COPY_LINK).putExtra(CortexService.EXTRA_LINK, url),
            flags
        )
        val title = if (program != null) lc.getString(R.string.server_notification_title, program, port)
        else lc.getString(R.string.server_notification_title_unknown, port)
        @Suppress("DEPRECATION") // Notification.Builder(Context) before API 26
        val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) Notification.Builder(context, CHANNEL_ID)
        else Notification.Builder(context)
        val notification = builder
            .setSmallIcon(R.drawable.ic_notification)
            .setContentTitle(title)
            .setContentText(lc.getString(R.string.server_notification_text, url))
            .setContentIntent(open)
            .setOnlyAlertOnce(true)
            .setShowWhen(false)
            .addAction(Notification.Action.Builder(null as android.graphics.drawable.Icon?, lc.getString(R.string.server_open), open).build())
            .addAction(Notification.Action.Builder(null as android.graphics.drawable.Icon?, lc.getString(R.string.server_copy_link), copy).build())
            .build()
        nm.notify(TAG, port, notification)
    }

    companion object {
        private const val TAG = "LocalServers"
        const val CHANNEL_ID = "cortex_servers"
        private const val POLL_SECONDS = 3L
        private const val IDLE_POLL_SECONDS = 15L
        private const val PROC_RETRY_MS = 10 * 60 * 1000L
        private const val GIVE_UP_MS = 60_000L
        private const val CONNECT_TIMEOUT_MS = 500
        private const val READ_TIMEOUT_MS = 1500
        private val LOOPBACKS = listOf(InetAddress.getByName("127.0.0.1"), InetAddress.getByName("::1"))
    }
}
