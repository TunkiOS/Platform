package org.tunki.platform;

import android.bluetooth.*;
import android.os.Build;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;
import java.util.*;
import java.util.concurrent.atomic.AtomicLong;

/** A connected device's attributes by instance. An identifier is a number for the device's database, which changes
 * when the database does, and one for the attribute, which is found again by the handle that Android gives. */
final class AndroidGATTClient {
    static final UUID CCCD = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb");
    private static final int STALE = 7, LONGEST = 512, NO_READING = 127;
    /** Counts the handlers. What was asked for one isn't told to the next. */
    private static int sessions;
    /** The current handler's number, or 0 without one. */
    private static volatile int current;
    private static final AtomicLong nextDatabase = new AtomicLong(1);
    private AndroidGATTClient() {}

    static boolean active() { return current != 0; }
    static void stop() { current = 0; }

    static JSONObject command(String op, JSONObject data) throws JSONException {
        if (op.equals("gatt.start")) { current = ++sessions; return PALHost.result(PALHost.SUCCESS, "session", current); }
        if (op.equals("gatt.stop")) { stop(); return PALHost.result(PALHost.SUCCESS); }
        if (current == 0) return PALHost.result(PALHost.INVALID);
        Peer peer = AndroidBluetooth.peer(data.getString("device"));
        return PALHost.result(peer == null ? PALHost.UNAVAILABLE : peer.command(op, data));
    }

    /** Something a device is asked. Android has one such thing under way at a time for each connection. */
    private abstract static class Work {
        final String kind; final int session = current;
        long database;
        Work(String kind) { this.kind = kind; }
        abstract boolean begin(BluetoothGatt gatt);
        /** Tells how it went: the platform layer's status, and ATT's or 0. */
        abstract void end(int status, int code, byte[] value);
    }

    /** What a connection's `Session` shares with this: its lock, and that one thing is asked at a time. */
    interface Turn {
        /** Takes the turn, unless something else has it or there is no connection. */
        boolean take();
        void give();
        BluetoothGatt gatt();
    }

    static final class Peer {
        private final String device; private final Turn turn;
        private long database = nextDatabase.getAndIncrement();
        /** What each attribute is found by, in the order that they became known. */
        private final List<String> keys = new ArrayList<>();
        private final Map<String, Integer> numbers = new HashMap<>();
        private final ArrayDeque<Work> waiting = new ArrayDeque<>();
        private Work running;
        /** Everything here happens with the turn's lock held. */
        Peer(String device, Turn turn) { this.device = device; this.turn = turn; }

        private void tell(int session, String event, Object... values) {
            if (session == 0 || session != current) return;
            Object[] all = Arrays.copyOf(values, values.length + 4);
            all[values.length] = "device"; all[values.length + 1] = device; all[values.length + 2] = "session"; all[values.length + 3] = session;
            PALHost.emit(event, all);
        }

        // Turns

        private int start(Work work) { work.database = database; waiting.add(work); next(); return PALHost.SUCCESS; }
        /** Begins what waits, once the turn is free. */
        void next() {
            synchronized (turn) {
                while (running == null && !waiting.isEmpty() && turn.take()) {
                    Work work = running = waiting.remove(); boolean begun = false;
                    if (work.database == database) try { begun = work.begin(turn.gatt()); } catch (RuntimeException failure) { /* It is told below. */ }
                    if (!begun) { running = null; turn.give(); work.end(work.database == database ? PALHost.UNAVAILABLE : STALE, 0, null); }
                }
            }
        }
        /** Android finished something of a kind. Returns whether it was asked here. */
        boolean finished(String kind, int status, byte[] value) {
            synchronized (turn) {
                Work work = running; if (work == null || !work.kind.equals(kind)) return false;
                running = null; turn.give();
                if (work.database != database) work.end(STALE, 0, null);
                else if (status == BluetoothGatt.GATT_SUCCESS) work.end(PALHost.SUCCESS, 0, value);
                else work.end(PALHost.UNAVAILABLE, code(status), null);
                next(); return true;
            }
        }
        /** ATT's error, unless the status is one that only Android has. */
        private static int code(int status) { return status > 0 && status <= 0xFF && status != BluetoothGatt.GATT_CONNECTION_CONGESTED ? status : 0; }
        void connected() {
            // Longer values than 20 bytes fit in one packet only if somebody asks for it, and Android doesn't by itself.
            if (active()) synchronized (turn) {
                start(new Work("mtu") {
                    @Override boolean begin(BluetoothGatt gatt) { return gatt.requestMtu(517); }
                    @Override void end(int status, int code, byte[] value) { /* It is told as a change. */ }
                });
            }
        }
        void disconnected() {
            synchronized (turn) {
                List<Work> lost = new ArrayList<>(waiting); if (running != null) lost.add(0, running);
                running = null; waiting.clear(); forget();
                for (Work work : lost) work.end(PALHost.UNAVAILABLE, 0, null);
            }
        }
        void invalidated() {
            synchronized (turn) { boolean known = !keys.isEmpty(); forget(); if (known) tell(current, "gatt.invalidated"); }
        }
        private void forget() { database = nextDatabase.getAndIncrement(); keys.clear(); numbers.clear(); }

        // Attributes

        private String identifier(String key) {
            Integer number = numbers.get(key);
            if (number == null) { keys.add(key); number = keys.size(); numbers.put(key, number); }
            return Long.toString(database << 16 | number);
        }
        /** An attribute's key, or null if it isn't of this database. */
        private String key(String identifier) {
            long value = Long.parseUnsignedLong(identifier); int index = (int) (value & 0xFFFF) - 1;
            return value >>> 16 == database && index >= 0 && index < keys.size() ? keys.get(index) : null;
        }
        private static String key(BluetoothGattService service) { return "s" + service.getInstanceId(); }
        private static String key(BluetoothGattCharacteristic characteristic) { return "c" + characteristic.getInstanceId(); }
        private BluetoothGattService service(String key) {
            for (BluetoothGattService service : turn.gatt().getServices()) if (key(service).equals(key)) return service;
            return null;
        }
        private BluetoothGattCharacteristic characteristic(String key) {
            for (BluetoothGattService service : turn.gatt().getServices())
                for (BluetoothGattCharacteristic characteristic : service.getCharacteristics()) if (key(characteristic).equals(key)) return characteristic;
            return null;
        }
        /** Android doesn't give a descriptor's handle, so it is found by its place. */
        private BluetoothGattDescriptor descriptor(String key) {
            int dot = key.indexOf('.'); BluetoothGattCharacteristic characteristic = characteristic("c" + key.substring(1, dot));
            int index = Integer.parseInt(key.substring(dot + 1));
            return characteristic != null && index < characteristic.getDescriptors().size() ? characteristic.getDescriptors().get(index) : null;
        }
        private JSONObject described(String key, UUID uuid, int properties, boolean primary) {
            return PALHost.object("id", identifier(key), "uuid", uuid.toString(), "properties", properties & 0xFF, "primary", primary);
        }
        private JSONObject described(BluetoothGattService service) { return described(key(service), service.getUuid(), 0, service.getType() == BluetoothGattService.SERVICE_TYPE_PRIMARY); }
        private void discovered(int session, String request, String parent, int kind, JSONArray found, int status, int code) {
            tell(session, "gatt.discovered", "request", request, "parent", parent, "kind", kind, "attributes", found, "status", status, "code", code);
        }

        int command(String op, JSONObject data) throws JSONException {
            synchronized (turn) {
                String request = data.getString("request"); BluetoothGatt gatt = turn.gatt();
                if (gatt == null) return PALHost.UNAVAILABLE;
                if (op.equals("gatt.services")) return services(request, data.getBoolean("primary"));
                if (op.equals("gatt.rssi")) return signalStrength(request);
                String identifier = data.getString("attribute"), key = key(identifier);
                if (key == null) return STALE;
                char kind = key.charAt(0);
                switch (op) {
                    case "gatt.included": case "gatt.characteristics": {
                        BluetoothGattService service = kind == 's' ? service(key) : null; if (service == null) return STALE;
                        JSONArray found = new JSONArray(); boolean included = op.equals("gatt.included");
                        if (included) for (BluetoothGattService other : service.getIncludedServices()) found.put(described(other));
                        else for (BluetoothGattCharacteristic one : service.getCharacteristics()) found.put(described(key(one), one.getUuid(), one.getProperties(), false));
                        discovered(current, request, identifier, included ? 1 : 2, found, PALHost.SUCCESS, 0); return PALHost.SUCCESS;
                    }
                    case "gatt.descriptors": {
                        BluetoothGattCharacteristic characteristic = kind == 'c' ? characteristic(key) : null; if (characteristic == null) return STALE;
                        JSONArray found = new JSONArray(); int index = 0;
                        for (BluetoothGattDescriptor one : characteristic.getDescriptors()) found.put(described("d" + key.substring(1) + "." + index++, one.getUuid(), 0, false));
                        discovered(current, request, identifier, 3, found, PALHost.SUCCESS, 0); return PALHost.SUCCESS;
                    }
                    case "gatt.read": return kind == 's' ? STALE : read(request, identifier, key, data.getInt("offset"));
                    case "gatt.write": return kind == 's' ? STALE : write(request, identifier, key, data.getInt("offset"), PALHost.unbase64(data), data.getBoolean("response"));
                    case "gatt.notifications": return kind != 'c' ? STALE : notifications(request, identifier, key, data.getBoolean("enabled"));
                    default: return PALHost.UNSUPPORTED;
                }
            }
        }
        private int services(String request, boolean primary) {
            return start(new Work("services") {
                @Override boolean begin(BluetoothGatt gatt) { return gatt.discoverServices(); }
                @Override void end(int status, int code, byte[] value) {
                    JSONArray found = new JSONArray();
                    if (status == PALHost.SUCCESS) for (BluetoothGattService service : turn.gatt().getServices())
                        if ((service.getType() == BluetoothGattService.SERVICE_TYPE_PRIMARY) == primary) found.put(described(service));
                    discovered(session, request, "0", 1, found, status, code);
                }
            });
        }
        private int signalStrength(String request) {
            return start(new Work("rssi") {
                @Override boolean begin(BluetoothGatt gatt) { return gatt.readRemoteRssi(); }
                @Override void end(int status, int code, byte[] value) {
                    int reading = value == null ? NO_READING : value[0];
                    tell(session, "gatt.rssi", "request", request, "rssi", reading >= -127 && reading <= 20 ? reading : NO_READING, "status", status, "code", code);
                }
            });
        }
        private int read(String request, String identifier, String key, int offset) {
            if (offset > LONGEST) return PALHost.INVALID;
            boolean isDescriptor = key.charAt(0) == 'd';
            return start(new Work(isDescriptor ? "readDescriptor" : "read") {
                @Override boolean begin(BluetoothGatt gatt) { return isDescriptor ? gatt.readDescriptor(descriptor(key)) : gatt.readCharacteristic(characteristic(key)); }
                @Override void end(int status, int code, byte[] value) {
                    // Android reads the whole value.
                    byte[] whole = value == null ? new byte[0] : value;
                    if (status == PALHost.SUCCESS && offset > whole.length) { status = PALHost.UNAVAILABLE; code = BluetoothGatt.GATT_INVALID_OFFSET; }
                    byte[] part = status == PALHost.SUCCESS ? Arrays.copyOfRange(whole, offset, whole.length) : new byte[0];
                    tell(session, "gatt.value", "request", request, "attribute", identifier, "data", PALHost.base64(part), "status", status, "code", code);
                }
            });
        }
        private int write(String request, String identifier, String key, int offset, byte[] bytes, boolean response) {
            boolean isDescriptor = key.charAt(0) == 'd';
            if (offset + bytes.length > LONGEST || isDescriptor && !response) return PALHost.INVALID;
            // Android always writes from a value's start.
            if (offset != 0) return PALHost.UNSUPPORTED;
            return start(new Work(isDescriptor ? "writeDescriptor" : "write") {
                @Override boolean begin(BluetoothGatt gatt) { return isDescriptor ? writeDescriptor(gatt, descriptor(key), bytes) : writeCharacteristic(gatt, characteristic(key), bytes, response); }
                @Override void end(int status, int code, byte[] value) { tell(session, "gatt.written", "request", request, "attribute", identifier, "status", status, "code", code); }
            });
        }
        private int notifications(String request, String identifier, String key, boolean enabled) {
            BluetoothGattCharacteristic known = characteristic(key); if (known == null) return STALE;
            boolean notifies = (known.getProperties() & BluetoothGattCharacteristic.PROPERTY_NOTIFY) != 0;
            if (!notifies && (known.getProperties() & BluetoothGattCharacteristic.PROPERTY_INDICATE) == 0) return PALHost.UNSUPPORTED;
            return start(new Work("writeDescriptor") {
                @Override boolean begin(BluetoothGatt gatt) {
                    BluetoothGattCharacteristic characteristic = characteristic(key); BluetoothGattDescriptor descriptor = characteristic.getDescriptor(CCCD);
                    return descriptor != null && gatt.setCharacteristicNotification(characteristic, enabled) && writeDescriptor(gatt, descriptor,
                        !enabled ? BluetoothGattDescriptor.DISABLE_NOTIFICATION_VALUE : notifies ? BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE : BluetoothGattDescriptor.ENABLE_INDICATION_VALUE);
                }
                @Override void end(int status, int code, byte[] value) {
                    if (enabled && status != PALHost.SUCCESS && turn.gatt() != null) {
                        BluetoothGattCharacteristic characteristic = characteristic(key);
                        if (characteristic != null) try { turn.gatt().setCharacteristicNotification(characteristic, false); } catch (RuntimeException ignored) { /* None come anyway. */ }
                    }
                    tell(session, "gatt.notifications", "request", request, "attribute", identifier, "enabled", enabled, "status", status, "code", code);
                }
            });
        }
        void changed(BluetoothGattCharacteristic characteristic, byte[] value) {
            synchronized (turn) {
                // Only discovery tells the program of an attribute.
                if (numbers.containsKey(key(characteristic)))
                    tell(current, "gatt.value", "request", "0", "attribute", identifier(key(characteristic)), "data", PALHost.base64(value), "status", PALHost.SUCCESS, "code", 0);
            }
        }
    }

    @SuppressWarnings("deprecation")
    static boolean writeCharacteristic(BluetoothGatt gatt, BluetoothGattCharacteristic characteristic, byte[] bytes, boolean response) {
        int type = response ? BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT : BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE;
        if (Build.VERSION.SDK_INT >= 33) return gatt.writeCharacteristic(characteristic, bytes, type) == BluetoothStatusCodes.SUCCESS;
        characteristic.setWriteType(type); return characteristic.setValue(bytes) && gatt.writeCharacteristic(characteristic);
    }
    @SuppressWarnings("deprecation")
    static boolean writeDescriptor(BluetoothGatt gatt, BluetoothGattDescriptor descriptor, byte[] bytes) {
        if (Build.VERSION.SDK_INT >= 33) return gatt.writeDescriptor(descriptor, bytes) == BluetoothStatusCodes.SUCCESS;
        return descriptor.setValue(bytes) && gatt.writeDescriptor(descriptor);
    }
}
