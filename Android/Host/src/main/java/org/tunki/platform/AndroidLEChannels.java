package org.tunki.platform;

import android.Manifest;
import android.bluetooth.*;
import org.json.JSONException;
import org.json.JSONObject;
import java.io.IOException;
import java.util.*;

/** L2CAP channels over Low Energy, as streams of bytes. Everything here is guarded by the class, except the threads
 * that wait for channels to open. */
final class AndroidLEChannels {
    private static int sessions;
    /** The current handler's number, or 0 without one. */
    private static int current;
    private static final Map<Integer, BluetoothServerSocket> listening = new HashMap<>();
    private static final Set<BluetoothSocket> opening = new HashSet<>();
    private AndroidLEChannels() {}

    static synchronized JSONObject command(String op, JSONObject data) throws JSONException {
        switch (op) {
            case "lec.start": if (current == 0) current = ++sessions; return PALHost.result(PALHost.SUCCESS, "session", current);
            case "lec.stop": shutdown(); return PALHost.result(PALHost.SUCCESS);
            case "lec.take": return SocketStream.take(data);
            default: break;
        }
        BluetoothAdapter adapter = PALHost.bluetoothAdapter();
        if (current == 0 || adapter == null || !adapter.isEnabled() || !PALHost.granted(Manifest.permission.BLUETOOTH_CONNECT)) return PALHost.result(PALHost.UNAVAILABLE);
        String request = data.getString("request");
        switch (op) {
            case "lec.publish": listen(adapter, request, data.getBoolean("encrypted")); return PALHost.result(PALHost.SUCCESS);
            case "lec.unpublish": {
                int psm = data.getInt("psm"); BluetoothServerSocket socket = listening.remove(psm);
                if (socket == null) return PALHost.result(PALHost.INVALID);
                SocketStream.closeQuietly(socket); tell("lec.unpublished", "request", request, "psm", psm, "status", PALHost.SUCCESS); return PALHost.result(PALHost.SUCCESS);
            }
            case "lec.open": open(adapter.getRemoteDevice(data.getString("device").toUpperCase(Locale.ROOT)), request, data.getInt("psm")); return PALHost.result(PALHost.SUCCESS);
            default: return PALHost.result(PALHost.UNSUPPORTED);
        }
    }
    static synchronized void shutdown() {
        current = 0;
        for (BluetoothServerSocket socket : listening.values()) SocketStream.closeQuietly(socket);
        for (BluetoothSocket socket : opening) SocketStream.closeQuietly(socket);
        listening.clear(); opening.clear();
    }
    private static void tell(String event, Object... values) {
        Object[] all = Arrays.copyOf(values, values.length + 2); all[values.length] = "session"; all[values.length + 1] = current;
        PALHost.emit(event, all);
    }

    private static void listen(BluetoothAdapter adapter, String request, boolean encrypted) {
        try {
            BluetoothServerSocket socket = encrypted ? adapter.listenUsingL2capChannel() : adapter.listenUsingInsecureL2capChannel(); int psm = socket.getPsm();
            listening.put(psm, socket); SocketStream.run(() -> accept(socket, psm));
            tell("lec.published", "request", request, "psm", psm, "status", PALHost.SUCCESS);
        } catch (IOException | RuntimeException failure) { tell("lec.published", "request", request, "psm", 0, "status", PALHost.UNAVAILABLE); }
    }
    private static void accept(BluetoothServerSocket from, int psm) {
        while (true) {
            final BluetoothSocket peer;
            try { peer = from.accept(); } catch (IOException ended) { break; }
            synchronized (AndroidLEChannels.class) {
                if (listening.get(psm) == from) opened(peer, "0", peer.getRemoteDevice().getAddress(), psm); else SocketStream.closeQuietly(peer);
            }
        }
        // It ends by itself when the radio is switched off.
        synchronized (AndroidLEChannels.class) { listening.remove(psm, from); }
        SocketStream.closeQuietly(from);
    }
    private static void open(BluetoothDevice device, String request, int psm) {
        final BluetoothSocket socket;
        // The secure kind pairs with a device that isn't paired, which only the device may ask for.
        try { socket = device.getBondState() == BluetoothDevice.BOND_BONDED ? device.createL2capChannel(psm) : device.createInsecureL2capChannel(psm); }
        catch (IOException failure) { failed(request, device.getAddress(), psm); return; }
        opening.add(socket); int asked = current;
        SocketStream.run(() -> {
            boolean isOpen = false;
            try { socket.connect(); isOpen = true; } catch (IOException | RuntimeException failure) { /* It is told below. */ }
            synchronized (AndroidLEChannels.class) {
                boolean wanted = opening.remove(socket) && asked == current;
                if (isOpen && wanted) opened(socket, request, device.getAddress(), psm);
                else { SocketStream.closeQuietly(socket); if (wanted) failed(request, device.getAddress(), psm); }
            }
        });
    }
    private static void failed(String request, String device, int psm) { tell("lec.opened", "request", request, "device", device, "psm", psm, "status", PALHost.UNAVAILABLE); }
    private static void opened(BluetoothSocket socket, String request, String device, int psm) {
        try { tell("lec.opened", "request", request, "device", device, "psm", psm, "status", PALHost.SUCCESS, "channel", SocketStream.open(socket)); }
        catch (IOException failure) { SocketStream.closeQuietly(socket); if (!request.equals("0")) failed(request, device, psm); }
    }
}
