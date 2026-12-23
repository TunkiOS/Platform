package org.tunki.platform;

import android.bluetooth.BluetoothSocket;
import android.os.ParcelFileDescriptor;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import org.json.JSONException;
import org.json.JSONObject;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.*;

/** A Bluetooth channel as a descriptor. Android gives a socket's streams but not its descriptor, so their bytes are
 * carried to and from one end of a local pair, whose other end is the program's. */
final class SocketStream {
    private static final Set<SocketStream> streams = new HashSet<>();
    /** The ends that the native side hasn't taken yet. */
    private static final Map<String, ParcelFileDescriptor> untaken = new HashMap<>();
    private static long next = 1;
    private final ParcelFileDescriptor kept;
    private final BluetoothSocket socket;
    private int running = 2;
    private SocketStream(BluetoothSocket socket, ParcelFileDescriptor kept) { this.socket = socket; this.kept = kept; }

    /** Starts to carry a connected socket's bytes, and returns the name to take its descriptor by. */
    static synchronized String open(BluetoothSocket socket) throws IOException {
        ParcelFileDescriptor[] pair = ParcelFileDescriptor.createSocketPair();
        SocketStream stream = new SocketStream(socket, pair[0]); String name = Long.toString(next++);
        streams.add(stream); untaken.put(name, pair[1]); stream.start(); return name;
    }
    static synchronized JSONObject take(JSONObject data) throws JSONException {
        ParcelFileDescriptor end = untaken.remove(data.getString("channel"));
        return end == null ? PALHost.result(PALHost.UNAVAILABLE) : PALHost.result(PALHost.SUCCESS, "fd", end.detachFd());
    }
    static synchronized void shutdown() {
        for (ParcelFileDescriptor end : untaken.values()) closeQuietly(end);
        untaken.clear();
        for (SocketStream stream : new ArrayList<>(streams)) stream.end();
    }

    private void start() {
        run(() -> { try { carry(socket.getInputStream(), new FileOutputStream(kept.getFileDescriptor())); } catch (IOException ended) { /* The device left. */ } finish(); });
        run(() -> { try { carry(new FileInputStream(kept.getFileDescriptor()), socket.getOutputStream()); } catch (IOException ended) { /* The program left. */ } finish(); });
    }
    private static void carry(InputStream from, OutputStream to) throws IOException {
        byte[] bytes = new byte[16 * 1024];
        for (int count; (count = from.read(bytes)) >= 0;) { to.write(bytes, 0, count); to.flush(); }
    }
    /** Either direction ending ends both. Shutting down wakes the other thread; the last one closes the descriptor. */
    private void finish() {
        end(); boolean last;
        synchronized (this) { last = --running == 0; }
        if (!last) return;
        closeQuietly(kept); synchronized (SocketStream.class) { streams.remove(this); }
    }
    private synchronized void end() {
        if (running > 0) try { Os.shutdown(kept.getFileDescriptor(), OsConstants.SHUT_RDWR); } catch (ErrnoException ignored) { /* It was already. */ }
        closeQuietly(socket);
    }

    static void run(Runnable body) { Thread thread = new Thread(body, "TKPBluetooth"); thread.setDaemon(true); thread.start(); }
    static void closeQuietly(java.io.Closeable value) { try { value.close(); } catch (IOException ignored) { /* It is gone either way. */ } }
}
