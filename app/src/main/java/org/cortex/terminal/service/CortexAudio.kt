package org.cortex.terminal.service

import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.os.Build
import android.os.FileObserver
import android.system.ErrnoException
import android.system.Os
import android.system.OsConstants
import android.system.StructPollfd
import android.util.Log
import java.io.File
import java.io.FileDescriptor
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference

/**
 * Shared sound playback bridge for both CLI sessions and the Desktop UI.
 *
 * PulseAudio writes 44.1 kHz 16-bit stereo PCM to a named pipe (`audio.fifo`), and this reads and
 * plays it via Android's [AudioTrack]. Uses [FileObserver] when the FIFO does not exist yet and
 * infinite kernel `poll()` with a wakeup pipe once idle, so there is zero background CPU overhead
 * when silent and immediate wake + low-latency playback (~40 ms buffer) when audio plays.
 */
object CortexAudio {
    private const val TAG = "CortexAudio"
    private const val SAMPLE_RATE = 44100
    private const val FRAME_BYTES = 4
    private const val IDLE_TRACK_RELEASE_MS = 3000

    // How long a wait for the pipe lasts before it is checked again, in case the watched
    // directory went away under the observer. Not a few seconds: that would wake the phone for
    // nothing all day when the desktop is never used.
    private const val PIPE_RECHECK_MS = 10 * 60 * 1000L

    private val lock = Any()
    private var current: Worker? = null

    /**
     * One reader of the pipe. Each has its own "active" flag and wake-up pipe: one that is being
     * stopped while the next starts must not see the new one's state and keep reading too.
     */
    private class Worker(val pipe: File) {
        @Volatile var active = true
        val wakeWriteFd = AtomicReference<FileDescriptor?>(null)
        @Volatile var fifoWaitLatch: CountDownLatch? = null
        lateinit var thread: Thread

        fun stop() {
            active = false
            fifoWaitLatch?.countDown()
            wakeWriteFd.get()?.let { fd ->
                try { Os.write(fd, byteArrayOf(1), 0, 1) } catch (_: Exception) {}
            }
            thread.interrupt()
        }
    }

    /** AudioTrack.write failed: the track is gone (audioserver restarted) or unusable. */
    internal class TrackFailed(val code: Int) : Exception("AudioTrack.write returned $code")

    fun start(pipe: File) {
        synchronized(lock) {
            val running = current
            if (running != null && running.pipe.absolutePath == pipe.absolutePath && running.thread.isAlive) {
                return
            }
            stopLocked()
            val w = Worker(pipe)
            w.thread = Thread({ loop(w) }, "Cortex-Audio").apply { isDaemon = true }
            current = w
            w.thread.start()
        }
    }

    fun stop() {
        synchronized(lock) {
            stopLocked()
        }
    }

    private fun stopLocked() {
        current?.stop()
        current = null
    }

    private fun loop(w: Worker) {
        val pipe = w.pipe
        var track: AudioTrack? = null
        val buffer = ByteArray(4096)
        val carry = ByteArray(FRAME_BYTES)
        var carryLen = 0

        var wakeFds: Array<FileDescriptor>? = null
        try {
            wakeFds = Os.pipe()
            w.wakeWriteFd.set(wakeFds[1])
        } catch (e: Exception) {
            Log.w(TAG, "pipe() unavailable: ${e.message}")
        }

        try {
            while (w.active) {
                var fd: FileDescriptor? = null
                try {
                    if (!pipe.exists()) {
                        track = releaseTrack(track)
                        carryLen = 0
                        waitForPipe(w)
                        continue
                    }

                    fd = Os.open(pipe.absolutePath, OsConstants.O_RDONLY or OsConstants.O_NONBLOCK, 0)
                    val fifoPoll = StructPollfd().apply {
                        this.fd = fd
                        events = OsConstants.POLLIN.toShort()
                    }
                    val wakePoll = wakeFds?.getOrNull(0)?.let { wfd ->
                        StructPollfd().apply {
                            this.fd = wfd
                            events = OsConstants.POLLIN.toShort()
                        }
                    }
                    val pollFds = if (wakePoll != null) arrayOf(fifoPoll, wakePoll) else arrayOf(fifoPoll)

                    while (w.active) {
                        val timeoutMs = if (track != null) IDLE_TRACK_RELEASE_MS else -1
                        val ready = Os.poll(pollFds, timeoutMs)
                        if (!w.active) break
                        if (wakePoll != null && (wakePoll.revents.toInt() and OsConstants.POLLIN) != 0) {
                            drainWake(wakePoll.fd)
                            if (!w.active) break
                        }
                        if (ready == 0) {
                            // Silence timeout: release AudioTrack so AudioFlinger resources are freed.
                            track = releaseTrack(track)
                            carryLen = 0
                            continue
                        }
                        if ((fifoPoll.revents.toInt() and (OsConstants.POLLIN or OsConstants.POLLHUP)) == 0) {
                            continue
                        }
                        val n = try {
                            Os.read(fd, buffer, 0, buffer.size)
                        } catch (e: ErrnoException) {
                            if (e.errno == OsConstants.EAGAIN) 0 else throw e
                        }
                        if (n <= 0) {
                            if ((fifoPoll.revents.toInt() and OsConstants.POLLHUP) != 0) {
                                track = releaseTrack(track)
                                carryLen = 0
                                Thread.sleep(200)
                                break
                            }
                            continue
                        }

                        val t = track ?: newTrack().also { track = it }
                        carryLen = try {
                            writeAlignedPcm(t, buffer, n, carry, carryLen)
                        } catch (e: TrackFailed) {
                            // A dead track (ERROR_DEAD_OBJECT after an audioserver restart) plays
                            // nothing ever again: the next data gets a new one.
                            Log.w(TAG, "sound: ${e.message}, opening a new AudioTrack")
                            track = releaseTrack(track)
                            0
                        }
                    }
                } catch (_: InterruptedException) {
                    break
                } catch (e: Exception) {
                    Log.w(TAG, "sound: ${e.message}")
                    track = releaseTrack(track)
                    carryLen = 0
                    try {
                        Thread.sleep(1000)
                    } catch (_: InterruptedException) {
                        break
                    }
                } finally {
                    fd?.let { try { Os.close(it) } catch (_: Exception) {} }
                }
            }
        } finally {
            releaseTrack(track)
            w.wakeWriteFd.set(null)
            wakeFds?.forEach { f -> try { Os.close(f) } catch (_: Exception) {} }
        }
    }

    internal fun writeAlignedPcm(
        track: AudioTrack,
        data: ByteArray,
        len: Int,
        carry: ByteArray,
        carryLen: Int
    ): Int {
        var offset = 0
        var cLen = carryLen
        if (cLen > 0) {
            val need = FRAME_BYTES - cLen
            if (len < need) {
                System.arraycopy(data, 0, carry, cLen, len)
                return cLen + len
            }
            System.arraycopy(data, 0, carry, cLen, need)
            writeFully(track, carry, 0, FRAME_BYTES)
            offset = need
            cLen = 0
        }
        val remaining = len - offset
        val aligned = remaining - (remaining % FRAME_BYTES)
        if (aligned > 0) {
            writeFully(track, data, offset, aligned)
        }
        val leftover = remaining - aligned
        if (leftover > 0) {
            System.arraycopy(data, offset + aligned, carry, 0, leftover)
        }
        return leftover
    }

    /** Writes all of [len] bytes; a negative result (the track failed) is thrown as [TrackFailed]. */
    private fun writeFully(track: AudioTrack, data: ByteArray, offset: Int, len: Int) {
        var done = 0
        var stalls = 0
        while (done < len) {
            val n = track.write(data, offset + done, len - done)
            if (n < 0) throw TrackFailed(n)
            if (n == 0 && ++stalls > 100) throw TrackFailed(0)
            done += n
        }
    }

    @Suppress("DEPRECATION")
    private fun waitForPipe(w: Worker) {
        val pipe = w.pipe
        val stateDir = pipe.parentFile ?: return
        val tmpDir = stateDir.parentFile
        val latch = CountDownLatch(1)
        w.fifoWaitLatch = latch
        if (!w.active) return

        val watchTarget = if (stateDir.isDirectory) stateDir else if (tmpDir?.isDirectory == true) tmpDir else null
        val observer = watchTarget?.let { dir ->
            object : FileObserver(dir.path, CREATE or MOVED_TO or CLOSE_WRITE) {
                override fun onEvent(event: Int, path: String?) {
                    if (!w.active || pipe.exists() || path == pipe.name || path == stateDir.name) {
                        latch.countDown()
                    }
                }
            }.also {
                try {
                    it.startWatching()
                } catch (_: Exception) {
                    latch.countDown()
                }
            }
        }

        try {
            if (pipe.exists() || !w.active) return
            if (observer != null) {
                // The observer wakes this when the pipe (or, watching the parent, its directory)
                // appears; the long timeout only covers the watched directory being replaced.
                latch.await(PIPE_RECHECK_MS, TimeUnit.MILLISECONDS)
            } else {
                // Not even the parent directory exists yet (no root file system)
                Thread.sleep(30_000L)
            }
        } finally {
            w.fifoWaitLatch = null
            try { observer?.stopWatching() } catch (_: Exception) {}
        }
    }

    private fun drainWake(fd: FileDescriptor?) {
        if (fd == null) return
        val tmp = ByteArray(64)
        val pfd = arrayOf(StructPollfd().apply {
            this.fd = fd
            events = OsConstants.POLLIN.toShort()
        })
        try {
            while (Os.poll(pfd, 0) > 0 && (pfd[0].revents.toInt() and OsConstants.POLLIN) != 0) {
                if (Os.read(fd, tmp, 0, tmp.size) <= 0) break
            }
        } catch (_: Exception) {
        }
    }

    private fun releaseTrack(track: AudioTrack?): AudioTrack? {
        if (track == null) return null
        try {
            track.pause()
            track.flush()
            track.stop()
        } catch (_: Exception) {
        }
        try {
            track.release()
        } catch (_: Exception) {
        }
        return null
    }

    private fun newTrack(): AudioTrack {
        val format = AudioFormat.Builder()
            .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
            .setSampleRate(SAMPLE_RATE)
            .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
            .build()
        val min = AudioTrack.getMinBufferSize(
            SAMPLE_RATE,
            AudioFormat.CHANNEL_OUT_STEREO,
            AudioFormat.ENCODING_PCM_16BIT
        ).coerceAtLeast(FRAME_BYTES)
        // ~40 ms low-latency buffer (clamped to hardware minimum and aligned to 4-byte frames)
        val lowLatencyBytes = ((SAMPLE_RATE * FRAME_BYTES / 25) and -FRAME_BYTES).coerceAtLeast(min)
        val builder = AudioTrack.Builder()
            .setAudioAttributes(
                AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_UNKNOWN)
                    .build()
            )
            .setAudioFormat(format)
            .setBufferSizeInBytes(lowLatencyBytes)
            .setTransferMode(AudioTrack.MODE_STREAM)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            builder.setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY)
        }
        return builder.build().also { it.play() }
    }
}
