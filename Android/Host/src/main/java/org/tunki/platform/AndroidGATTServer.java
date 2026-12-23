package org.tunki.platform;

import android.Manifest;
import android.bluetooth.*;
import android.os.Build;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;
import java.util.*;

/** This device's attributes by the identifiers that the program gave them. The program answers requests when it wants
 * to, and each central is notified by itself. Everything here is guarded by the class. */
final class AndroidGATTServer {
    private static final int STALE = 7;
    private static final int UNLIKELY = 0x0E, NOT_FOUND = 0x0A, IMPROPERLY_CONFIGURED = 0xFD;
    private static final int LONGEST = 512, NOTIFICATIONS = 64, SMALLEST_MTU = 23;
    /** As long as the protocol waits for an answer. */
    private static final long PATIENCE = 30_000;
    private static int sessions;
    private static long nextTransaction = 1;
    /** What the current handler published, or null without one. */
    private static AndroidGATTServer server;

    private final int session = ++sessions;
    private BluetoothGattServer gatt;
    /** Services that were published, and those that Android is still to add: it adds one at a time. */
    private final Map<Long, Service> services = new HashMap<>();
    private final ArrayDeque<Service> adding = new ArrayDeque<>();
    private final Set<Long> taken = new HashSet<>();
    /** Published characteristics, by the program's identifier and by Android's handle. */
    private final Map<Long, Characteristic> characteristics = new HashMap<>();
    private final Map<Integer, Characteristic> handles = new HashMap<>();
    private final Map<String, Central> centrals = new HashMap<>();
    private final Map<String, Transaction> transactions = new HashMap<>();
    private final ArrayDeque<Notification> notifications = new ArrayDeque<>();
    private Notification sending;
    private AndroidGATTServer() {}

    private static final class Attribute {
        final long id; final boolean readable, writable;
        /** What a read answers without asking the program, or null. */
        final byte[] value;
        Attribute(JSONObject data) throws JSONException {
            id = Long.parseUnsignedLong(data.getString("id")); int permissions = data.getInt("permissions");
            readable = (permissions & 0x15) != 0; writable = (permissions & 0x2A) != 0;
            value = data.has("data") ? PALHost.unbase64(data) : null;
        }
    }
    private static final class Characteristic {
        final Attribute attribute; final BluetoothGattCharacteristic platform;
        /** The program's descriptors. Android's list has the one that configures notifications after them. */
        final List<Attribute> descriptors = new ArrayList<>();
        Characteristic(Attribute attribute, BluetoothGattCharacteristic platform) { this.attribute = attribute; this.platform = platform; }
        int configurations() { return (platform.getProperties() & 0x10) >> 4 | (platform.getProperties() & 0x20) >> 4; }
    }
    private static final class Service {
        final String request; final long id; final BluetoothGattService platform; final List<Characteristic> characteristics = new ArrayList<>();
        Service(String request, long id, BluetoothGattService platform) { this.request = request; this.id = id; this.platform = platform; }
        List<Long> identifiers() {
            List<Long> all = new ArrayList<>(); all.add(id);
            for (Characteristic one : characteristics) { all.add(one.attribute.id); for (Attribute descriptor : one.descriptors) all.add(descriptor.id); }
            return all;
        }
    }
    private static final class Central {
        final BluetoothDevice device; int mtu = SMALLEST_MTU; PreparedWrites prepared;
        /** 1 for notifications or 2 for indications, by characteristic. */
        final Map<Long, Integer> subscriptions = new HashMap<>();
        Central(BluetoothDevice device) { this.device = device; }
    }
    private static final class Transaction {
        final BluetoothDevice central; final int request, offset, limit; final boolean read, answered;
        Transaction(BluetoothDevice central, int request, int offset, int limit, boolean read, boolean answered) {
            this.central = central; this.request = request; this.offset = offset; this.limit = limit; this.read = read; this.answered = answered;
        }
    }
    private static final class Notification {
        final String request; final BluetoothDevice central; final Characteristic characteristic; final boolean indication; final byte[] bytes;
        Notification(String request, BluetoothDevice central, Characteristic characteristic, boolean indication, byte[] bytes) {
            this.request = request; this.central = central; this.characteristic = characteristic; this.indication = indication; this.bytes = bytes;
        }
    }

    static synchronized boolean active() { return server != null; }
    /** A connected central's negotiated MTU, or 0. */
    static synchronized int mtu(String device) { Central central = server == null ? null : server.centrals.get(device); return central == null ? 0 : central.mtu; }
    static synchronized void shutdown() {
        AndroidGATTServer old = server; server = null;
        if (old != null && old.gatt != null) try { old.gatt.close(); } catch (SecurityException ignored) { /* It is gone with the permission. */ }
    }
    static synchronized JSONObject command(String op, JSONObject data) throws JSONException {
        if (op.equals("gatts.start")) { if (server == null) server = new AndroidGATTServer(); return PALHost.result(PALHost.SUCCESS, "session", server.session); }
        if (op.equals("gatts.stop")) { shutdown(); return PALHost.result(PALHost.SUCCESS); }
        return PALHost.result(server == null ? PALHost.UNAVAILABLE : server.perform(op, data));
    }
    private int perform(String op, JSONObject data) throws JSONException {
        switch (op) {
            case "gatts.publish": return publish(data);
            case "gatts.unpublish": return unpublish(data.getString("request"), Long.parseUnsignedLong(data.getString("id")));
            case "gatts.respond": return respond(data.getString("transaction"), data.getInt("code"), PALHost.unbase64(data));
            case "gatts.canNotify": {
                JSONArray names = data.getJSONArray("centrals"); List<String> all = new ArrayList<>();
                for (int i = 0; i < names.length(); i++) all.add(names.getString(i));
                return canNotify(all, Long.parseUnsignedLong(data.getString("id")), data.getInt("length"));
            }
            case "gatts.notify": return notify(data.getString("request"), data.getString("device"), Long.parseUnsignedLong(data.getString("id")), PALHost.unbase64(data));
            default: return PALHost.UNSUPPORTED;
        }
    }
    private void tell(String event, Object... values) {
        Object[] all = Arrays.copyOf(values, values.length + 2); all[values.length] = "session"; all[values.length + 1] = session;
        PALHost.emit(event, all);
    }

    // Services

    private static int permissions(int value) {
        // The strictest of each kind. Android has none for an authorization, but the program is asked about every request.
        int read = (value & 0x10) != 0 ? BluetoothGattCharacteristic.PERMISSION_READ_ENCRYPTED_MITM : (value & 0x04) != 0 ? BluetoothGattCharacteristic.PERMISSION_READ_ENCRYPTED : (value & 0x01) != 0 ? BluetoothGattCharacteristic.PERMISSION_READ : 0;
        int write = (value & 0x20) != 0 ? BluetoothGattCharacteristic.PERMISSION_WRITE_ENCRYPTED_MITM : (value & 0x08) != 0 ? BluetoothGattCharacteristic.PERMISSION_WRITE_ENCRYPTED : (value & 0x02) != 0 ? BluetoothGattCharacteristic.PERMISSION_WRITE : 0;
        return read | write;
    }
    private int publish(JSONObject data) throws JSONException {
        BluetoothAdapter adapter = PALHost.bluetoothAdapter();
        if (adapter == null || !adapter.isEnabled() || !PALHost.granted(Manifest.permission.BLUETOOTH_CONNECT)) return PALHost.UNAVAILABLE;
        BluetoothGattService platform = new BluetoothGattService(ServiceRecord.uuid(data.getString("uuid")), data.getBoolean("primary") ? BluetoothGattService.SERVICE_TYPE_PRIMARY : BluetoothGattService.SERVICE_TYPE_SECONDARY);
        Service service = new Service(data.getString("request"), Long.parseUnsignedLong(data.getString("id")), platform);
        JSONArray included = data.getJSONArray("included");
        for (int i = 0; i < included.length(); i++) {
            Service other = services.get(Long.parseUnsignedLong(included.getString(i)));
            if (other == null || !platform.addService(other.platform)) return PALHost.INVALID;
        }
        JSONArray list = data.getJSONArray("characteristics");
        for (int i = 0; i < list.length(); i++) {
            JSONObject definition = list.getJSONObject(i); int properties = definition.getInt("properties");
            Characteristic characteristic = new Characteristic(new Attribute(definition), new BluetoothGattCharacteristic(ServiceRecord.uuid(definition.getString("uuid")), properties, permissions(definition.getInt("permissions"))));
            JSONArray descriptors = definition.getJSONArray("descriptors");
            for (int j = 0; j < descriptors.length(); j++) {
                JSONObject descriptor = descriptors.getJSONObject(j); UUID uuid = ServiceRecord.uuid(descriptor.getString("uuid"));
                // Centrals configure notifications with one that is added below.
                if (uuid.equals(AndroidGATTClient.CCCD)) return PALHost.INVALID;
                characteristic.descriptors.add(new Attribute(descriptor));
                characteristic.platform.addDescriptor(new BluetoothGattDescriptor(uuid, permissions(descriptor.getInt("permissions"))));
            }
            if (characteristic.configurations() != 0) characteristic.platform.addDescriptor(new BluetoothGattDescriptor(AndroidGATTClient.CCCD, BluetoothGattDescriptor.PERMISSION_READ | BluetoothGattDescriptor.PERMISSION_WRITE));
            platform.addCharacteristic(characteristic.platform); service.characteristics.add(characteristic);
        }
        List<Long> identifiers = service.identifiers(); Set<Long> own = new HashSet<>(identifiers);
        if (own.contains(0L) || own.size() != identifiers.size() || !Collections.disjoint(taken, own)) return PALHost.INVALID;
        if (gatt == null) gatt = PALHost.context.getSystemService(BluetoothManager.class).openGattServer(PALHost.context, callback);
        if (gatt == null) return PALHost.UNAVAILABLE;
        taken.addAll(own); adding.add(service); if (adding.size() == 1) addNext();
        return PALHost.SUCCESS;
    }
    private void addNext() {
        while (!adding.isEmpty()) {
            boolean begun = false;
            try { begun = gatt.addService(adding.peek().platform); } catch (SecurityException failure) { /* It is told below. */ }
            if (begun) return;
            published(adding.remove(), PALHost.UNAVAILABLE);
        }
    }
    private void published(Service service, int status) {
        if (status == PALHost.SUCCESS) services.put(service.id, service); else taken.removeAll(service.identifiers());
        tell("gatts.published", "request", service.request, "id", Long.toUnsignedString(service.id), "status", status);
    }
    private int unpublish(String request, long id) {
        Service service = services.get(id); if (service == null) return STALE;
        boolean removed = gatt.removeService(service.platform);
        if (removed) {
            services.remove(id); taken.removeAll(service.identifiers());
            for (Characteristic one : service.characteristics) {
                characteristics.remove(one.attribute.id); handles.values().remove(one);
                for (Central central : centrals.values()) central.subscriptions.remove(one.attribute.id);
            }
        }
        tell("gatts.unpublished", "request", request, "id", Long.toUnsignedString(id), "status", removed ? PALHost.SUCCESS : PALHost.UNAVAILABLE);
        return PALHost.SUCCESS;
    }

    // Requests

    private void send(BluetoothDevice central, int request, int status, int offset, byte[] value) { gatt.sendResponse(central, request, status, offset, value); }
    private Central central(BluetoothDevice device) { return centrals.computeIfAbsent(device.getAddress(), key -> new Central(device)); }
    private String begin(Transaction transaction) {
        String name = Long.toString(nextTransaction++); transactions.put(name, transaction);
        PALHost.main.postDelayed(() -> { synchronized (AndroidGATTServer.class) { if (server == this) respond(name, UNLIKELY, new byte[0]); } }, PATIENCE);
        return name;
    }
    private int respond(String name, int status, byte[] value) {
        if (value.length > LONGEST) return PALHost.INVALID;
        Transaction transaction = transactions.remove(name); if (transaction == null) return STALE;
        if (!transaction.answered) return PALHost.SUCCESS;
        return answer(transaction, status, value) ? PALHost.SUCCESS : PALHost.UNAVAILABLE;
    }
    /** Answers with a whole value, of which a read gets the part that it asked for. */
    private boolean answer(Transaction transaction, int status, byte[] value) {
        byte[] part = null;
        if (transaction.read && status == 0) {
            if (transaction.offset > value.length) status = PreparedWrites.INVALID_OFFSET;
            else part = Arrays.copyOfRange(value, transaction.offset, Math.min(value.length, transaction.offset + transaction.limit));
        }
        try { return gatt.sendResponse(transaction.central, transaction.request, status, transaction.offset, part); } catch (SecurityException failure) { return false; }
    }
    private void read(BluetoothDevice device, int request, int offset, Attribute attribute) {
        Transaction transaction = new Transaction(device, request, offset, central(device).mtu - 1, true, true);
        if (attribute == null) answer(transaction, NOT_FOUND, null);
        else if (!attribute.readable) answer(transaction, BluetoothGatt.GATT_READ_NOT_PERMITTED, null);
        else if (attribute.value != null) answer(transaction, 0, attribute.value);
        else if (offset > LONGEST) answer(transaction, PreparedWrites.INVALID_OFFSET, null);
        else tell("gatts.read", "transaction", begin(transaction), "device", device.getAddress(), "id", Long.toUnsignedString(attribute.id), "offset", offset, "maximum", transaction.limit);
    }
    private void write(BluetoothDevice device, int request, Attribute attribute, boolean prepared, boolean response, int offset, byte[] value) {
        int status = attribute == null ? NOT_FOUND : !attribute.writable ? BluetoothGatt.GATT_WRITE_NOT_PERMITTED : value.length > LONGEST ? PreparedWrites.INVALID_LENGTH : 0;
        if (status == 0 && prepared) {
            Central central = central(device); if (central.prepared == null) central.prepared = new PreparedWrites();
            status = central.prepared.add(attribute.id, offset, value);
        } else if (status == 0 && offset != 0) status = PreparedWrites.INVALID_OFFSET;
        // The central compares what it is answered with the part that it sent.
        if (status != 0 || prepared) { if (response) send(device, request, status, offset, status == 0 ? value : null); return; }
        ask(new Transaction(device, request, offset, 0, false, response), Collections.singletonMap(attribute.id, value), false);
    }
    private void ask(Transaction transaction, Map<Long, byte[]> values, boolean prepared) {
        JSONArray writes = new JSONArray();
        for (Map.Entry<Long, byte[]> entry : values.entrySet()) writes.put(PALHost.object("id", Long.toUnsignedString(entry.getKey()), "data", PALHost.base64(entry.getValue())));
        tell("gatts.write", "transaction", begin(transaction), "device", transaction.central.getAddress(), "writes", writes, "prepared", prepared);
    }
    private void execute(BluetoothDevice device, int request, boolean execute) {
        Central central = central(device); PreparedWrites prepared = central.prepared; central.prepared = null;
        Map<Long, byte[]> values = new LinkedHashMap<>(); int status = execute && prepared != null ? prepared.join(values) : 0;
        if (status != 0 || values.isEmpty()) send(device, request, status, 0, null);
        else ask(new Transaction(device, request, 0, 0, false, true), values, true);
    }
    private void configure(BluetoothDevice device, int request, Characteristic characteristic, boolean prepared, boolean response, int offset, byte[] value) {
        int status = prepared ? BluetoothGatt.GATT_REQUEST_NOT_SUPPORTED : offset != 0 ? PreparedWrites.INVALID_OFFSET : value.length != 2 ? PreparedWrites.INVALID_LENGTH : 0;
        if (status == 0 && (value[1] != 0 || (value[0] & ~characteristic.configurations()) != 0)) status = IMPROPERLY_CONFIGURED;
        if (response) send(device, request, status, offset, null);
        if (status != 0) return;
        int bits = value[0]; long id = characteristic.attribute.id; Map<Long, Integer> subscriptions = central(device).subscriptions;
        Integer before = bits == 0 ? subscriptions.remove(id) : subscriptions.put(id, bits);
        if ((before == null ? 0 : before) != bits) tell("gatts.subscription", "device", device.getAddress(), "id", Long.toUnsignedString(id), "configuration", bits);
    }
    /** A program's descriptor, or null for the one that configures notifications. */
    private static Attribute descriptor(Characteristic characteristic, BluetoothGattDescriptor descriptor) {
        int index = 0;
        for (BluetoothGattDescriptor one : characteristic.platform.getDescriptors()) {
            // Android's own object, or another for the same descriptor. Two of a kind differ only as objects.
            if (one == descriptor) break;
            index++;
        }
        if (index == characteristic.platform.getDescriptors().size()) {
            index = 0;
            for (BluetoothGattDescriptor one : characteristic.platform.getDescriptors()) { if (one.getUuid().equals(descriptor.getUuid())) break; index++; }
        }
        return index < characteristic.descriptors.size() ? characteristic.descriptors.get(index) : null;
    }

    private final BluetoothGattServerCallback callback = new BluetoothGattServerCallback() {
        /** Does something unless this server is gone. */
        private void perform(Runnable body) {
            synchronized (AndroidGATTServer.class) { if (server == AndroidGATTServer.this) try { body.run(); } catch (SecurityException ignored) { /* The permission was taken back. */ } }
        }
        @Override public void onServiceAdded(int status, BluetoothGattService added) {
            perform(() -> {
                Service service = adding.poll(); if (service == null) return;
                if (status == BluetoothGatt.GATT_SUCCESS) for (int i = 0; i < service.characteristics.size() && i < added.getCharacteristics().size(); i++) {
                    Characteristic one = service.characteristics.get(i);
                    characteristics.put(one.attribute.id, one); handles.put(added.getCharacteristics().get(i).getInstanceId(), one);
                }
                published(service, status == BluetoothGatt.GATT_SUCCESS ? PALHost.SUCCESS : PALHost.UNAVAILABLE); addNext();
            });
        }
        @Override public void onConnectionStateChange(BluetoothDevice device, int status, int state) {
            perform(() -> {
                if (state == BluetoothProfile.STATE_CONNECTED) central(device);
                else if (state == BluetoothProfile.STATE_DISCONNECTED && centrals.remove(device.getAddress()) != null) {
                    transactions.values().removeIf(item -> item.central.equals(device));
                    List<Notification> lost = new ArrayList<>();
                    if (sending != null && sending.central.equals(device)) { lost.add(sending); sending = null; }
                    for (Notification item : notifications) if (item.central.equals(device)) lost.add(item);
                    notifications.removeAll(lost);
                    for (Notification item : lost) finished(item, PALHost.UNAVAILABLE);
                    tell("gatts.disconnected", "device", device.getAddress()); sendNext();
                }
            });
        }
        @Override public void onMtuChanged(BluetoothDevice device, int mtu) { perform(() -> { central(device).mtu = mtu; PALHost.emit("bt.mtuChanged", "device", device.getAddress(), "mtu", mtu); }); }
        @Override public void onCharacteristicReadRequest(BluetoothDevice device, int request, int offset, BluetoothGattCharacteristic characteristic) {
            perform(() -> { Characteristic known = handles.get(characteristic.getInstanceId()); read(device, request, offset, known == null ? null : known.attribute); });
        }
        @Override public void onCharacteristicWriteRequest(BluetoothDevice device, int request, BluetoothGattCharacteristic characteristic, boolean prepared, boolean response, int offset, byte[] value) {
            perform(() -> { Characteristic known = handles.get(characteristic.getInstanceId()); write(device, request, known == null ? null : known.attribute, prepared, response, offset, value); });
        }
        @Override public void onDescriptorReadRequest(BluetoothDevice device, int request, int offset, BluetoothGattDescriptor descriptor) {
            perform(() -> {
                Characteristic known = handles.get(descriptor.getCharacteristic().getInstanceId()); boolean configures = known != null && descriptor(known, descriptor) == null;
                if (!configures) { read(device, request, offset, known == null ? null : descriptor(known, descriptor)); return; }
                Integer bits = central(device).subscriptions.get(known.attribute.id);
                answer(new Transaction(device, request, offset, 2, true, true), 0, new byte[]{bits == null ? 0 : bits.byteValue(), 0});
            });
        }
        @Override public void onDescriptorWriteRequest(BluetoothDevice device, int request, BluetoothGattDescriptor descriptor, boolean prepared, boolean response, int offset, byte[] value) {
            perform(() -> {
                Characteristic known = handles.get(descriptor.getCharacteristic().getInstanceId()); Attribute own = known == null ? null : descriptor(known, descriptor);
                if (known != null && own == null) configure(device, request, known, prepared, response, offset, value);
                else write(device, request, own, prepared, response, offset, value);
            });
        }
        @Override public void onExecuteWrite(BluetoothDevice device, int request, boolean execute) { perform(() -> execute(device, request, execute)); }
        @Override public void onNotificationSent(BluetoothDevice device, int status) {
            perform(() -> {
                Notification item = sending; if (item == null || !item.central.equals(device)) return;
                sending = null; boolean sent = status == BluetoothGatt.GATT_SUCCESS;
                finished(item, sent ? PALHost.SUCCESS : PALHost.UNAVAILABLE); sendNext();
            });
        }
    };

    // Notifications

    private int canNotify(List<String> names, long id, int length) {
        if (length > LONGEST || names.size() > NOTIFICATIONS || new HashSet<>(names).size() != names.size()) return PALHost.INVALID;
        if (!characteristics.containsKey(id)) return STALE;
        if (notifications.size() + (sending == null ? 0 : 1) + names.size() > NOTIFICATIONS) return PALHost.NO_MEMORY;
        for (String name : names) {
            Central central = centrals.get(name); Integer bits = central == null ? null : central.subscriptions.get(id);
            if (bits == null || length > central.mtu - 3) return PALHost.INVALID;
            // An indication waits for the last one's confirmation.
            if (bits == 2 && indicating(central.device)) return PALHost.NO_MEMORY;
        }
        return PALHost.SUCCESS;
    }
    private boolean indicating(BluetoothDevice device) {
        if (sending != null && sending.indication && sending.central.equals(device)) return true;
        for (Notification item : notifications) if (item.indication && item.central.equals(device)) return true;
        return false;
    }
    private int notify(String request, String name, long id, byte[] bytes) {
        int status = canNotify(Collections.singletonList(name), id, bytes.length); if (status != PALHost.SUCCESS) return status;
        Central central = centrals.get(name);
        notifications.add(new Notification(request, central.device, characteristics.get(id), central.subscriptions.get(id) == 2, bytes)); sendNext(); return PALHost.SUCCESS;
    }
    /** Android sends one at a time, and tells when it has. */
    private void sendNext() {
        while (sending == null && !notifications.isEmpty()) {
            Notification item = notifications.remove(); boolean begun = false;
            try { begun = send(item); } catch (SecurityException failure) { /* It is told below. */ }
            if (begun) sending = item; else finished(item, PALHost.UNAVAILABLE);
        }
    }
    @SuppressWarnings("deprecation")
    private boolean send(Notification item) {
        BluetoothGattCharacteristic characteristic = item.characteristic.platform;
        if (Build.VERSION.SDK_INT >= 33) return gatt.notifyCharacteristicChanged(item.central, characteristic, item.indication, item.bytes) == BluetoothStatusCodes.SUCCESS;
        return characteristic.setValue(item.bytes) && gatt.notifyCharacteristicChanged(item.central, characteristic, item.indication);
    }
    private void finished(Notification item, int status) {
        tell("gatts.notified", "request", item.request, "device", item.central.getAddress(), "id", Long.toUnsignedString(item.characteristic.attribute.id), "status", status);
    }
}
