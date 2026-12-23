package org.tunki.platform;

import android.Manifest;
import android.app.Activity;
import android.bluetooth.*;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Build;
import android.os.ParcelFileDescriptor;
import android.os.ParcelUuid;
import android.os.Parcelable;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.*;
import java.util.concurrent.ConcurrentHashMap;

/** Classic Bluetooth, with the public API only. Android asks the user about
 * pairing itself, names RFCOMM channels by service, and has no way for an app
 * to end a connection or forget a pairing. Everything here is guarded by the
 * class, except the threads that open channels and carry their bytes. */
final class AndroidBluetoothClassic {
    /** How long a device has to answer. */
    private static final long PATIENCE = 30_000;
    /** Counts the handlers. What was asked for one isn't told to the next. */
    private static int session;
    private static boolean registered, inquiring;
    /** Devices that connected or disconnected while somebody listened: Android doesn't tell of earlier ones. */
    private static final Set<String> connected = new HashSet<>();
    private static final List<Waiting> waiting = new ArrayList<>();
    /** The numbers that are listened on. They are this app's own, as Android chooses the real ones. */
    private static final Set<Integer> listening = new HashSet<>();
    private static final Map<Long, Server> servers = new HashMap<>();
    private static final Set<Channel> channels = new HashSet<>();
    private static final Set<BluetoothSocket> opening = new HashSet<>();
    /** The ends of channels that the native side hasn't taken yet. */
    private static final Map<String, ParcelFileDescriptor> untaken = new HashMap<>();
    private static long nextRecord = 1, nextChannel = 1;
    private AndroidBluetoothClassic() {}

    /** A request that a broadcast answers. */
    private static final class Waiting {
        final String event, request, device; final UUID service;
        Waiting(String event, String request, String device, UUID service) { this.event = event; this.request = request; this.device = device; this.service = service; }
    }
    private static boolean may(String permission) { return PALHost.granted(permission); }
    private static BluetoothAdapter radio() {
        BluetoothAdapter adapter = PALHost.bluetoothAdapter();
        return adapter != null && adapter.isEnabled() ? adapter : null;
    }
    private static JSONObject ok() { return PALHost.result(PALHost.SUCCESS); }
    private static JSONObject unavailable() { return PALHost.result(PALHost.UNAVAILABLE); }
    private static void tell(String event, Object... values) {
        if (!registered) return;
        Object[] all = Arrays.copyOf(values, values.length + 2); all[values.length] = "session"; all[values.length + 1] = session;
        PALHost.emit(event, all);
    }

    static synchronized JSONObject command(String op, JSONObject data) throws JSONException {
        switch (op) {
            case "btc.start": stop(); session++; register(); return PALHost.result(PALHost.SUCCESS, "session", session);
            case "btc.stop": stop(); return ok();
            case "btc.take": {
                ParcelFileDescriptor end = untaken.remove(data.getString("channel"));
                return end == null ? unavailable() : PALHost.result(PALHost.SUCCESS, "fd", end.detachFd());
            }
            case "btc.stopListening": return listening.remove(data.getInt("number")) ? ok() : PALHost.result(PALHost.INVALID);
            case "btc.unpublish": {
                Server server = servers.remove(Long.parseLong(data.getString("record")));
                if (server == null) return PALHost.result(PALHost.INVALID);
                server.close(); return ok();
            }
            default: break;
        }
        BluetoothAdapter adapter = PALHost.bluetoothAdapter();
        if (adapter == null || !may(Manifest.permission.BLUETOOTH_CONNECT)) return unavailable();
        switch (op) {
            case "btc.controller": {
                String name = adapter.getName();
                return PALHost.result(PALHost.SUCCESS, "name", name == null ? "" : name, "powered", adapter.isEnabled(), "discoverable", discoverable(adapter));
            }
            case "btc.name": return adapter.setName(data.getString("name")) ? ok() : unavailable();
            case "btc.discoverable": return setDiscoverable(adapter, data.getBoolean("value"));
            case "btc.devices": return PALHost.result(PALHost.SUCCESS, "devices", devices(adapter));
            case "btc.inquire":
                if (!registered) return PALHost.result(PALHost.INVALID);
                if (!adapter.isEnabled() || !may(Manifest.permission.BLUETOOTH_SCAN)) return unavailable();
                if (!inquiring && !adapter.startDiscovery()) return unavailable();
                inquiring = true; return ok();
            case "btc.stopInquiry": stopInquiry(); return ok();
            case "btc.connect": case "btc.pair": case "btc.find": return ask(adapter, op, data);
            case "btc.publish": return publish(adapter, data);
            case "btc.listen": return listen(data);
            case "btc.open": return open(adapter, data);
            default: return PALHost.result(PALHost.UNSUPPORTED);
        }
    }

    // The controller and devices

    private static boolean discoverable(BluetoothAdapter adapter) {
        return may(Manifest.permission.BLUETOOTH_SCAN) && adapter.getScanMode() == BluetoothAdapter.SCAN_MODE_CONNECTABLE_DISCOVERABLE;
    }
    /** Android asks the user, and ends it after two minutes. */
    private static JSONObject setDiscoverable(BluetoothAdapter adapter, boolean value) {
        if (value == discoverable(adapter)) return ok();
        Activity activity = PALHost.activity;
        if (!value) return PALHost.result(PALHost.UNSUPPORTED);
        if (activity == null) return unavailable();
        PALHost.main.post(() -> {
            try { activity.startActivity(new Intent(BluetoothAdapter.ACTION_REQUEST_DISCOVERABLE)); } catch (RuntimeException ignored) { /* It stays as it is. */ }
        });
        return ok();
    }
    private static boolean lowEnergyOnly(BluetoothDevice device) { return device.getType() == BluetoothDevice.DEVICE_TYPE_LE; }
    private static JSONObject describe(BluetoothDevice device) {
        JSONArray services = new JSONArray(); ParcelUuid[] uuids = device.getUuids();
        if (uuids != null) for (ParcelUuid uuid : uuids) services.put(uuid.toString());
        JSONObject result = PALHost.object("address", device.getAddress(), "class", number(device.getBluetoothClass()),
            "paired", device.getBondState() == BluetoothDevice.BOND_BONDED, "connected", connected.contains(device.getAddress()), "services", services);
        name(result, device.getName()); return result;
    }
    /** The 24-bit class of device: its service bits are told one by one. */
    private static int number(BluetoothClass type) {
        if (type == null) return 0;
        int result = type.getDeviceClass(); for (int bit = 1 << 13; bit < 1 << 24; bit <<= 1) if (type.hasService(bit)) result |= bit;
        return result;
    }
    private static void name(JSONObject device, String name) {
        try { if (name != null) device.put("name", name); } catch (JSONException impossible) { throw new IllegalStateException(impossible); }
    }
    private static JSONArray devices(BluetoothAdapter adapter) {
        JSONArray result = new JSONArray(); Set<String> seen = new HashSet<>();
        for (BluetoothDevice device : adapter.getBondedDevices()) if (!lowEnergyOnly(device)) { seen.add(device.getAddress()); result.put(describe(device)); }
        for (String address : connected) if (!seen.contains(address)) result.put(describe(adapter.getRemoteDevice(address)));
        return result;
    }
    private static void stopInquiry() {
        if (!inquiring) return;
        inquiring = false; BluetoothAdapter adapter = PALHost.bluetoothAdapter();
        if (adapter != null && may(Manifest.permission.BLUETOOTH_SCAN)) adapter.cancelDiscovery();
    }

    // Requests that broadcasts answer

    private static JSONObject ask(BluetoothAdapter adapter, String event, JSONObject data) throws JSONException {
        if (!registered) return PALHost.result(PALHost.INVALID);
        BluetoothDevice device = adapter.getRemoteDevice(data.getString("device").toUpperCase(Locale.ROOT));
        String service = data.optString("service");
        Waiting request = new Waiting(event, data.getString("request"), device.getAddress(), service.isEmpty() ? null : ServiceRecord.uuid(service));
        if (!adapter.isEnabled()) return unavailable();
        boolean isPairing = event.equals("btc.pair");
        if (isPairing ? device.getBondState() == BluetoothDevice.BOND_BONDED : event.equals("btc.connect") && connected.contains(request.device)) {
            finish(request, true, null); return ok();
        }
        // An app can't connect to a device by itself, but asking for its services does.
        // An inquiry would make either slow, or fail.
        if (may(Manifest.permission.BLUETOOTH_SCAN)) adapter.cancelDiscovery();
        if (!(isPairing ? device.createBond() : device.fetchUuidsWithSdp())) return unavailable();
        waiting.add(request);
        // Android ends a pairing itself, as the user may take their time.
        if (!isPairing) PALHost.main.postDelayed(() -> { synchronized (AndroidBluetoothClassic.class) { if (waiting.remove(request)) finish(request, false, null); } }, PATIENCE);
        return ok();
    }
    private static void finish(Waiting request, boolean succeeded, ParcelUuid[] uuids) {
        JSONArray records = new JSONArray();
        if (succeeded && request.event.equals("btc.find")) for (ParcelUuid uuid : uuids) {
            if (request.service == null || request.service.equals(uuid.getUuid())) records.put(PALHost.base64(ServiceRecord.of(uuid.getUuid())));
        }
        tell(request.event, "request", request.request, "device", request.device, "status", succeeded ? PALHost.SUCCESS : PALHost.UNAVAILABLE, "records", records);
    }
    private static void answer(String event, String device, boolean succeeded, ParcelUuid[] uuids) {
        for (Iterator<Waiting> all = waiting.iterator(); all.hasNext();) {
            Waiting request = all.next();
            if (!request.event.equals(event) || device != null && !request.device.equals(device)) continue;
            all.remove(); finish(request, succeeded, uuids);
        }
    }

    // Broadcasts

    private static final BroadcastReceiver receiver = new BroadcastReceiver() {
        @Override public void onReceive(Context context, Intent intent) {
            synchronized (AndroidBluetoothClassic.class) {
                if (!registered) return;
                try { received(intent); } catch (SecurityException ignored) { /* The permission was taken away. */ }
            }
        }
    };
    private static void register() {
        IntentFilter filter = new IntentFilter();
        for (String action : new String[] {
            BluetoothAdapter.ACTION_STATE_CHANGED, BluetoothAdapter.ACTION_SCAN_MODE_CHANGED, BluetoothAdapter.ACTION_LOCAL_NAME_CHANGED, BluetoothAdapter.ACTION_DISCOVERY_FINISHED,
            BluetoothDevice.ACTION_FOUND, BluetoothDevice.ACTION_ACL_CONNECTED, BluetoothDevice.ACTION_ACL_DISCONNECTED, BluetoothDevice.ACTION_BOND_STATE_CHANGED,
            BluetoothDevice.ACTION_NAME_CHANGED, BluetoothDevice.ACTION_CLASS_CHANGED, BluetoothDevice.ACTION_UUID }) filter.addAction(action);
        // Only the system may send these, but its Bluetooth service is an app like others: a receiver that isn't exported would miss them.
        if (Build.VERSION.SDK_INT >= 33) PALHost.context.registerReceiver(receiver, filter, Context.RECEIVER_EXPORTED);
        else PALHost.context.registerReceiver(receiver, filter);
        registered = true;
    }
    private static void received(Intent intent) {
        String action = intent.getAction(); if (action == null) return;
        switch (action) {
            case BluetoothAdapter.ACTION_STATE_CHANGED: {
                int state = intent.getIntExtra(BluetoothAdapter.EXTRA_STATE, BluetoothAdapter.ERROR);
                if (state == BluetoothAdapter.STATE_OFF) {
                    connected.clear();
                    for (String event : new String[] {"btc.connect", "btc.pair", "btc.find"}) answer(event, null, false, null);
                    inquiryFinished(PALHost.UNAVAILABLE);
                } else if (state == BluetoothAdapter.STATE_ON) for (Server server : servers.values()) server.open();
                if (state == BluetoothAdapter.STATE_OFF || state == BluetoothAdapter.STATE_ON) tell("btc.controller");
                return;
            }
            case BluetoothAdapter.ACTION_SCAN_MODE_CHANGED: case BluetoothAdapter.ACTION_LOCAL_NAME_CHANGED: tell("btc.controller"); return;
            case BluetoothAdapter.ACTION_DISCOVERY_FINISHED: inquiryFinished(PALHost.SUCCESS); return;
            default: break;
        }
        BluetoothDevice device = intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE);
        if (device == null || lowEnergyOnly(device)) return;
        String address = device.getAddress();
        switch (action) {
            case BluetoothDevice.ACTION_FOUND: {
                if (!inquiring) return;
                JSONObject found = describe(device); short rssi = intent.getShortExtra(BluetoothDevice.EXTRA_RSSI, Short.MIN_VALUE);
                name(found, intent.getStringExtra(BluetoothDevice.EXTRA_NAME));
                if (rssi == Short.MIN_VALUE) tell("btc.found", "info", found); else tell("btc.found", "info", found, "rssi", (int) rssi);
                return;
            }
            case BluetoothDevice.ACTION_ACL_CONNECTED:
                if (lowEnergyLink(intent)) return;
                connected.add(address); answer("btc.connect", address, true, null); break;
            case BluetoothDevice.ACTION_ACL_DISCONNECTED:
                if (lowEnergyLink(intent)) return;
                connected.remove(address); break;
            case BluetoothDevice.ACTION_BOND_STATE_CHANGED: {
                int state = intent.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, BluetoothDevice.ERROR);
                if (state == BluetoothDevice.BOND_BONDED) answer("btc.pair", address, true, null);
                else if (state == BluetoothDevice.BOND_NONE) {
                    answer("btc.pair", address, false, null);
                    if (intent.getIntExtra(BluetoothDevice.EXTRA_PREVIOUS_BOND_STATE, BluetoothDevice.ERROR) == BluetoothDevice.BOND_BONDED && !connected.contains(address)) { tell("btc.removed", "device", address); return; }
                } else return;
                break;
            }
            case BluetoothDevice.ACTION_UUID: {
                Parcelable[] found = intent.getParcelableArrayExtra(BluetoothDevice.EXTRA_UUID); ParcelUuid[] uuids = null;
                if (found != null) uuids = Arrays.copyOf(found, found.length, ParcelUuid[].class);
                answer("btc.find", address, uuids != null, uuids);
                // A device that answered has connected, which was told before this.
                answer("btc.connect", address, connected.contains(address), null); break;
            }
            default: break;
        }
        tell("btc.changed", "info", describe(device));
    }
    private static boolean lowEnergyLink(Intent intent) {
        return Build.VERSION.SDK_INT >= 33 && intent.getIntExtra(BluetoothDevice.EXTRA_TRANSPORT, BluetoothDevice.TRANSPORT_AUTO) == BluetoothDevice.TRANSPORT_LE;
    }
    private static void inquiryFinished(int status) {
        // Android tells of the inquiries of other apps too.
        if (!inquiring) return;
        inquiring = false; tell("btc.inquiryFinished", "status", status);
    }

    // Records and incoming channels. Android publishes a record for as long as it listens for its service.

    private static JSONObject publish(BluetoothAdapter adapter, JSONObject data) throws JSONException {
        if (!registered) return PALHost.result(PALHost.INVALID);
        ServiceRecord record = ServiceRecord.parse(PALHost.unbase64(data));
        if (record.channel == 0) return PALHost.result(PALHost.UNSUPPORTED);
        if (!adapter.isEnabled()) return unavailable();
        Server server = new Server(record); long id = nextRecord++;
        boolean opened = server.open(); if (opened) servers.put(id, server);
        tell("btc.published", "request", data.getString("request"), "record", Long.toString(id), "status", opened ? PALHost.SUCCESS : PALHost.UNAVAILABLE);
        return ok();
    }
    private static JSONObject listen(JSONObject data) throws JSONException {
        if (!registered) return PALHost.result(PALHost.INVALID);
        int number = data.getInt("number"); if (number > 30) return PALHost.result(PALHost.INVALID);
        if (number == 0) for (number = 1; number <= 30 && (listening.contains(number) || published(number)); number++);
        if (number > 30 || !listening.add(number)) return unavailable();
        tell("btc.listening", "request", data.getString("request"), "number", number, "status", PALHost.SUCCESS); return ok();
    }
    private static boolean published(int number) { for (Server server : servers.values()) if (server.record.channel == number) return true; return false; }

    private static final class Server {
        final ServiceRecord record;
        private BluetoothServerSocket socket;
        Server(ServiceRecord record) { this.record = record; }
        boolean open() {
            BluetoothAdapter adapter = radio(); if (adapter == null || socket != null) return socket != null;
            final BluetoothServerSocket opened;
            // It always asks for pairing and encryption: a record comes before anybody says whether its channel needs them.
            try { opened = adapter.listenUsingRfcommWithServiceRecord(record.name.isEmpty() ? record.service.toString() : record.name, record.service); }
            catch (IOException | SecurityException failure) { return false; }
            socket = opened; run(() -> accept(opened)); return true;
        }
        private void accept(BluetoothServerSocket from) {
            while (true) {
                final BluetoothSocket peer;
                try { peer = from.accept(); } catch (IOException ended) { break; }
                synchronized (AndroidBluetoothClassic.class) {
                    if (socket != from || !registered || !listening.contains(record.channel)) { closeQuietly(peer); continue; }
                    opened(peer, "0", record.channel);
                }
            }
            synchronized (AndroidBluetoothClassic.class) { if (socket == from) socket = null; }
            closeQuietly(from);
        }
        void close() { BluetoothServerSocket old = socket; socket = null; if (old != null) closeQuietly(old); }
    }

    // Channels

    private static JSONObject open(BluetoothAdapter adapter, JSONObject data) throws JSONException {
        if (!registered) return PALHost.result(PALHost.INVALID);
        BluetoothDevice device = adapter.getRemoteDevice(data.getString("device").toUpperCase(Locale.ROOT));
        UUID service = ServiceRecord.uuid(data.getString("service")); String request = data.getString("request");
        if (!adapter.isEnabled()) return unavailable();
        final BluetoothSocket socket;
        try { socket = data.getBoolean("encrypted") ? device.createRfcommSocketToServiceRecord(service) : device.createInsecureRfcommSocketToServiceRecord(service); }
        catch (IOException failure) { return unavailable(); }
        if (may(Manifest.permission.BLUETOOTH_SCAN)) adapter.cancelDiscovery();
        opening.add(socket); int asked = session;
        run(() -> {
            boolean isOpen = false;
            try { socket.connect(); isOpen = true; } catch (IOException | RuntimeException failure) { /* It is told below. */ }
            synchronized (AndroidBluetoothClassic.class) {
                boolean wanted = opening.remove(socket) && registered && asked == session;
                if (isOpen && wanted) opened(socket, request, 0);
                else { closeQuietly(socket); if (wanted) failed(request, device.getAddress()); }
            }
        });
        return ok();
    }
    private static void failed(String request, String device) { tell("btc.opened", "request", request, "device", device, "number", 0, "status", PALHost.UNAVAILABLE); }
    private static void opened(BluetoothSocket socket, String request, int number) {
        String device = socket.getRemoteDevice().getAddress(); Channel channel;
        try { channel = new Channel(socket); } catch (IOException failure) { closeQuietly(socket); if (!request.equals("0")) failed(request, device); return; }
        String id = Long.toString(nextChannel++); channels.add(channel); untaken.put(id, channel.given); channel.start();
        tell("btc.opened", "request", request, "device", device, "number", number, "status", PALHost.SUCCESS, "channel", id,
            "incoming", socket.getMaxReceivePacketSize(), "outgoing", socket.getMaxTransmitPacketSize());
    }

    /** Android gives a socket's streams but not its descriptor, so their bytes are carried to and from one end of a local pair. */
    private static final class Channel {
        final ParcelFileDescriptor given;
        private final ParcelFileDescriptor kept;
        private final BluetoothSocket socket;
        private int running = 2;
        Channel(BluetoothSocket socket) throws IOException {
            this.socket = socket; ParcelFileDescriptor[] pair = ParcelFileDescriptor.createSocketPair(); kept = pair[0]; given = pair[1];
        }
        void start() {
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
            closeQuietly(kept); synchronized (AndroidBluetoothClassic.class) { channels.remove(this); }
        }
        synchronized void end() {
            if (running > 0) try { Os.shutdown(kept.getFileDescriptor(), OsConstants.SHUT_RDWR); } catch (ErrnoException ignored) { /* It was already. */ }
            closeQuietly(socket);
        }
    }

    private static void run(Runnable body) { Thread thread = new Thread(body, "TKPBluetooth"); thread.setDaemon(true); thread.start(); }
    private static void closeQuietly(java.io.Closeable value) { try { value.close(); } catch (IOException ignored) { /* It is gone either way. */ } }

    /** Ends what the handler asked for. Its channels, records and listeners stay. */
    private static void stop() {
        if (!registered) return;
        try { stopInquiry(); } catch (SecurityException ignored) { /* It ends by itself. */ }
        PALHost.context.unregisterReceiver(receiver); registered = false;
        waiting.clear(); connected.clear();
        for (BluetoothSocket socket : opening) closeQuietly(socket);
        opening.clear();
    }
    static synchronized void shutdown() {
        stop(); listening.clear();
        for (Server server : servers.values()) server.close();
        servers.clear();
        for (ParcelFileDescriptor end : untaken.values()) closeQuietly(end);
        untaken.clear();
        for (Channel channel : new ArrayList<>(channels)) channel.end();
    }
}
