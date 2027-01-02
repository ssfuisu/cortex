package org.cortex.terminal.service;

import android.content.Context;
import android.media.midi.*;
import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.util.Log;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.util.HashSet;
import java.util.concurrent.*;

/** MIDI 1.0 byte streams. IN/OUT are named from the Linux client's point of view. */
public final class CortexMidi {
    private static CortexMidi instance;
    private final MidiManager manager;
    private final File path;
    private final LocalSocket owner = new LocalSocket();
    private final HashSet<LocalSocket> clients = new HashSet<>();
    private volatile boolean stopped;

    private CortexMidi(MidiManager manager, File dir) {
        this.manager = manager;
        path = new File(dir, "midi.sock");
    }

    public static synchronized void start(Context context, File dir) {
        if (instance != null) return;
        MidiManager manager = context.getSystemService(MidiManager.class);
        if (manager == null) return;
        instance = new CortexMidi(manager, dir);
        new Thread(instance::listen, "CortexMidi").start();
    }

    public static synchronized void stop() {
        if (instance == null) return;
        instance.shutdown();
        instance = null;
    }

    private synchronized void shutdown() {
        stopped = true;
        try { owner.close(); } catch (IOException ignored) {}
        for (LocalSocket s : clients) {
            try { s.close(); } catch (IOException ignored) {}
        }
        path.delete();
    }

    private void listen() {
        try {
            LocalServerSocket server;
            synchronized (this) {
                if (stopped) return;
                path.getParentFile().mkdirs();
                path.delete();
                owner.bind(new LocalSocketAddress(path.getPath(), LocalSocketAddress.Namespace.FILESYSTEM));
                // LocalServerSocket shares the descriptor owned by owner.
                server = new LocalServerSocket(owner.getFileDescriptor());
            }
            while (!stopped) {
                LocalSocket socket = server.accept();
                synchronized (this) {
                    if (stopped || clients.size() >= 16 ||
                            socket.getPeerCredentials().getUid() != Process.myUid()) {
                        socket.close();
                        continue;
                    }
                    clients.add(socket);
                }
                new Thread(() -> serve(socket), "CortexMidiClient").start();
            }
        } catch (IOException | RuntimeException e) {
            if (!stopped) Log.w("CortexMidi", "MIDI listener unavailable", e);
        }
    }

    @SuppressWarnings("deprecation") // getDevices returns MIDI 1.0 devices across API 24+
    private void serve(LocalSocket socket) {
        try (LocalSocket client = socket) {
            client.setSoTimeout(5000);
            InputStream in = client.getInputStream();
            OutputStream out = client.getOutputStream();
            StringBuilder line = new StringBuilder();
            for (;;) {
                int c = in.read();
                if (c == '\n') break;
                if (c < 32 || c > 126 || line.length() >= 80) return;
                line.append((char)c);
            }
            client.setSoTimeout(0);
            String cmd = line.toString();
            boolean list = cmd.equals("LIST");
            if (list) out.write(0);
            for (MidiDeviceInfo info : manager.getDevices()) {
                for (MidiDeviceInfo.PortInfo port : info.getPorts()) {
                    boolean send = port.getType() == MidiDeviceInfo.PortInfo.TYPE_INPUT;
                    String key = (send ? "OUT " : "IN ") + info.getId() + ":" + port.getPortNumber();
                    if (list) {
                        String name = info.getProperties().getString(MidiDeviceInfo.PROPERTY_NAME, "MIDI");
                        String row = key + " " + name + " " + port.getName();
                        out.write((row.replaceAll("\\p{Cc}", " ") + "\n").getBytes(StandardCharsets.UTF_8));
                    } else if (cmd.equals(key)) {
                        try (MidiDevice device = open(info)) {
                            if (device != null) stream(device, port.getPortNumber(), send, in, out);
                        }
                        return;
                    }
                }
            }
            if (!list) out.write(1);
        } catch (IOException | RuntimeException e) {
            if (!stopped) Log.d("CortexMidi", "MIDI client closed", e);
        } finally {
            synchronized (this) { clients.remove(socket); }
        }
    }

    private MidiDevice open(MidiDeviceInfo info) {
        CompletableFuture<MidiDevice> ready = new CompletableFuture<>();
        manager.openDevice(info, device -> {
            if (!ready.complete(device) && device != null) {
                try { device.close(); } catch (IOException ignored) {}
            }
        }, new Handler(Looper.getMainLooper()));
        try {
            return ready.get(4, TimeUnit.SECONDS);
        } catch (InterruptedException | ExecutionException | TimeoutException e) {
            if (!ready.cancel(false)) return ready.getNow(null);
            return null;
        }
    }

    private static void stream(MidiDevice device, int number, boolean send,
                               InputStream in, OutputStream out) throws IOException {
        if (send) {
            try (MidiInputPort port = device.openInputPort(number)) {
                if (port == null) { out.write(1); return; }
                out.write(0);
                byte[] bytes = new byte[1024];
                int n;
                while ((n = in.read(bytes)) > 0) port.send(bytes, 0, n);
            }
        } else {
            try (MidiOutputPort port = device.openOutputPort(number)) {
                if (port == null) { out.write(1); return; }
                out.write(0);
                port.connect(new MidiReceiver() {
                    @Override public void onSend(byte[] msg, int offset, int count, long time)
                            throws IOException {
                        out.write(msg, offset, count);
                    }
                });
                while (in.read() >= 0) { /* wait for disconnect */ }
            }
        }
    }
}
