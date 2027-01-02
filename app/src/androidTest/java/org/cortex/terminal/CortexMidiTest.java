package org.cortex.terminal;

import android.content.Context;
import android.media.midi.MidiManager;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;

import androidx.test.platform.app.InstrumentationRegistry;

import org.cortex.terminal.service.CortexMidi;
import org.junit.Test;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import static org.junit.Assert.*;
import static org.junit.Assume.assumeNotNull;

public class CortexMidiTest {
    private static int request(File path, String command) throws Exception {
        for (int attempt = 0; ; attempt++) {
            try (LocalSocket socket = new LocalSocket()) {
                try {
                    socket.connect(new LocalSocketAddress(path.getPath(), LocalSocketAddress.Namespace.FILESYSTEM));
                } catch (IOException e) {
                    if (attempt >= 40) throw e;
                    Thread.sleep(50);
                    continue;
                }
                socket.setSoTimeout(2000);
                socket.getOutputStream().write(command.getBytes(StandardCharsets.US_ASCII));
                return socket.getInputStream().read();
            }
        }
    }

    @Test public void listRejectAndRestart() throws Exception {
        Context context = InstrumentationRegistry.getInstrumentation().getTargetContext();
        assumeNotNull(context.getSystemService(MidiManager.class));
        File dir = new File(context.getCacheDir(), "midi-test");
        File path = new File(dir, "midi.sock");
        for (int i = 0; i < 2; ++i) {
            CortexMidi.start(context, dir);
            try {
                assertEquals(0, request(path, "LIST\n"));
                assertEquals(1, request(path, "OUT invalid\n"));
            } finally {
                CortexMidi.stop();
            }
            assertFalse(path.exists());
        }
    }
}
