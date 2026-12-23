package org.tunki.platform;

import android.Manifest;
import android.bluetooth.*;
import android.bluetooth.le.*;
import android.os.Build;
import android.os.ParcelUuid;
import org.json.JSONArray;
import org.json.JSONObject;
import org.json.JSONException;
import java.util.*;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicLong;

final class AndroidBluetooth {
    private static final UUID CCCD = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb");
    private static final Map<String, Session> connections = new ConcurrentHashMap<>();
    private static final Set<String> discovered = ConcurrentHashMap.newKeySet();
    private static volatile boolean duplicateScans, scanning;
    private static volatile BluetoothGattServer server;
    private static final ArrayDeque<BluetoothGattService> pendingServices = new ArrayDeque<>();
    private static volatile String publishToken;
    private static volatile boolean publishing;
    private static final Map<String, ServerRequest> serverRequests = new ConcurrentHashMap<>();
    private static final Map<String, Map<String, Boolean>> subscriptions = new ConcurrentHashMap<>();
    private static final ArrayDeque<ServerNotification> notifications = new ArrayDeque<>();
    private static ServerNotification sending;
    private static final class ServerNotification {
        final BluetoothDevice central;
        final BluetoothGattCharacteristic characteristic;
        final boolean indication;
        final byte[] bytes;
        ServerNotification(BluetoothDevice central, BluetoothGattCharacteristic characteristic, boolean indication, byte[] bytes) {
            this.central = central; this.characteristic = characteristic; this.indication = indication; this.bytes = bytes;
        }
    }
    private static final Map<String, BluetoothDevice> centrals = new ConcurrentHashMap<>();
    private static final AtomicLong nextServerRequest = new AtomicLong();
    private static volatile boolean advertising;

    private static boolean permitted() {
        return PALHost.granted(Manifest.permission.BLUETOOTH_SCAN) && PALHost.granted(Manifest.permission.BLUETOOTH_CONNECT) && PALHost.granted(Manifest.permission.BLUETOOTH_ADVERTISE);
    }
    private static UUID uuid(String text) {
        if (text.length() == 4) text = "0000" + text + "-0000-1000-8000-00805f9b34fb";
        if (text.length() == 8) text = text + "-0000-1000-8000-00805f9b34fb";
        return UUID.fromString(text);
    }
    private static int status(int value) { return value == BluetoothGatt.GATT_SUCCESS ? PALHost.SUCCESS : PALHost.UNAVAILABLE; }
    private static final ScanCallback scanCallback = new ScanCallback() {
        @Override public void onScanResult(int type, ScanResult result) {
            if (!scanning) return;
            String id = result.getDevice().getAddress();
            if (!duplicateScans && !discovered.add(id)) return;
            ScanRecord record = result.getScanRecord();
            PALHost.emit("bt.discovered", "device", id, "name", record == null ? null : record.getDeviceName(), "rssi", result.getRssi(), "data", PALHost.base64(record == null ? null : record.getBytes()));
        }
        @Override public void onScanFailed(int error) { scanning = false; PALHost.emit("bt.state", "state", 4); }
    };
    private static final class Session extends BluetoothGattCallback implements AndroidGATTClient.Turn {
        final String device, connectRequest;
        volatile BluetoothGatt gatt;
        volatile boolean connected;
        volatile int mtu = 23;
        private String request, operation, attribute;
        /** The device's attributes by instance. What is asked there, and by UUID here, takes turns. */
        final AndroidGATTClient.Peer peer;
        Session(String device, String request) { this.device = device; this.connectRequest = request; this.peer = new AndroidGATTClient.Peer(device, this); }
        @Override public boolean take() { return begin("instance", null, null); }
        @Override public void give() { finish("instance"); }
        @Override public BluetoothGatt gatt() { return gatt; }
        synchronized boolean begin(String operation, String request, String attribute) {
            if (this.operation != null || !connected) return false;
            this.operation = operation; this.request = request; this.attribute = attribute; return true;
        }
        synchronized String finish(String expected) {
            if (!expected.equals(operation)) return null;
            String result = request; request = null; operation = null; attribute = null;
            if (!expected.equals("instance")) peer.next();
            return result;
        }
        @Override public void onConnectionStateChange(BluetoothGatt gatt, int status, int newState) {
            this.gatt = gatt;
            if (newState == BluetoothProfile.STATE_CONNECTED && status == BluetoothGatt.GATT_SUCCESS) {
                connected = true; PALHost.emit("bt.connected", "request", connectRequest, "device", device, "status", PALHost.SUCCESS); peer.connected();
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                if (!connected) PALHost.emit("bt.connected", "request", connectRequest, "device", device, "status", PALHost.UNAVAILABLE);
                else PALHost.emit("bt.disconnected", "device", device, "status", status(status));
                failPending(); connected = false; peer.disconnected(); connections.remove(device, this); gatt.close();
            }
        }
        private synchronized void failPending() {
            if (operation == null) return;
            if (operation.equals("services")) PALHost.emit("bt.services", "request", request, "device", device, "status", PALHost.UNAVAILABLE, "services", new JSONArray());
            else if (operation.equals("read")) PALHost.emit("bt.value", "request", request, "device", device, "characteristic", attribute, "status", PALHost.UNAVAILABLE, "data", "");
            else if (operation.equals("write")) PALHost.emit("bt.written", "request", request, "device", device, "characteristic", attribute, "status", PALHost.UNAVAILABLE);
            request = null; operation = null; attribute = null;
        }
        @Override public void onMtuChanged(BluetoothGatt gatt, int mtu, int status) {
            if (status == BluetoothGatt.GATT_SUCCESS) { this.mtu = mtu; PALHost.emit("bt.mtuChanged", "device", device, "mtu", mtu); }
            peer.finished("mtu", status, null);
        }
        @Override public void onServiceChanged(BluetoothGatt gatt) { peer.invalidated(); }
        @Override public void onReadRemoteRssi(BluetoothGatt gatt, int rssi, int status) { peer.finished("rssi", status, new byte[]{(byte) rssi}); }
        @Override public void onDescriptorRead(BluetoothGatt gatt, BluetoothGattDescriptor descriptor, int status, byte[] value) { peer.finished("readDescriptor", status, value); }
        @SuppressWarnings("deprecation")
        @Override public void onDescriptorRead(BluetoothGatt gatt, BluetoothGattDescriptor descriptor, int status) { if (Build.VERSION.SDK_INT < 33) peer.finished("readDescriptor", status, descriptor.getValue()); }
        @Override public void onServicesDiscovered(BluetoothGatt gatt, int code) {
            if (peer.finished("services", code, null)) return;
            String request = finish("services"); if (request == null) return;
            JSONArray ids = new JSONArray(); if (code == BluetoothGatt.GATT_SUCCESS) for (BluetoothGattService service : gatt.getServices()) ids.put(service.getUuid().toString());
            PALHost.emit("bt.services", "request", request, "device", device, "status", status(code), "services", ids);
        }
        private void readResult(BluetoothGattCharacteristic characteristic, byte[] value, int code) {
            if (peer.finished("read", code, value)) return;
            String request = finish("read"); if (request == null) return;
            PALHost.emit("bt.value", "request", request, "device", device, "characteristic", characteristic.getUuid().toString(), "status", status(code), "data", PALHost.base64(value));
        }
        @Override public void onCharacteristicRead(BluetoothGatt gatt, BluetoothGattCharacteristic characteristic, byte[] value, int code) { readResult(characteristic, value, code); }
        @Override public void onCharacteristicRead(BluetoothGatt gatt, BluetoothGattCharacteristic characteristic, int code) { if (Build.VERSION.SDK_INT < 33) readResult(characteristic, characteristic.getValue(), code); }
        @Override public void onCharacteristicWrite(BluetoothGatt gatt, BluetoothGattCharacteristic characteristic, int code) {
            if (peer.finished("write", code, null)) return;
            String request = finish("write"); if (request != null) PALHost.emit("bt.written", "request", request, "device", device, "characteristic", characteristic.getUuid().toString(), "status", status(code));
            else finish("writeWithoutResponse");
        }
        private void changed(BluetoothGattCharacteristic characteristic, byte[] value) { PALHost.emit("bt.value", "request", "0", "device", device, "characteristic", characteristic.getUuid().toString(), "status", PALHost.SUCCESS, "data", PALHost.base64(value)); peer.changed(characteristic, value); }
        @Override public void onCharacteristicChanged(BluetoothGatt gatt, BluetoothGattCharacteristic characteristic, byte[] value) { changed(characteristic, value); }
        @Override public void onCharacteristicChanged(BluetoothGatt gatt, BluetoothGattCharacteristic characteristic) { if (Build.VERSION.SDK_INT < 33) changed(characteristic, characteristic.getValue()); }
        @Override public void onDescriptorWrite(BluetoothGatt gatt, BluetoothGattDescriptor descriptor, int status) { if (!peer.finished("writeDescriptor", status, null)) finish("descriptor"); }
        BluetoothGattCharacteristic characteristic(UUID id) {
            BluetoothGattCharacteristic found = null;
            if (gatt == null) return null;
            for (BluetoothGattService service : gatt.getServices()) {
                BluetoothGattCharacteristic match = service.getCharacteristic(id);
                if (match != null) { if (found != null) return null; found = match; }
            }
            return found;
        }
    }
    /** A connected device's attributes by instance, or null. */
    static AndroidGATTClient.Peer peer(String device) { Session session = connections.get(device); return session != null && session.connected ? session.peer : null; }
    static JSONObject command(String op, JSONObject data) throws JSONException {
        BluetoothAdapter adapter = PALHost.bluetoothAdapter();
        if (op.equals("bt.state")) return PALHost.result(PALHost.SUCCESS, "state", adapter == null ? 1 : !permitted() ? 2 : adapter.isEnabled() ? 4 : 3);
        if (adapter == null) return PALHost.result(PALHost.UNSUPPORTED);
        if (!permitted()) return PALHost.result(PALHost.UNAVAILABLE);
        if (op.equals("bt.scan")) {
            if (!adapter.isEnabled() || adapter.getBluetoothLeScanner() == null) return PALHost.result(PALHost.UNAVAILABLE);
            stopScan(); discovered.clear(); duplicateScans = data.optBoolean("duplicates");
            List<ScanFilter> filters = new ArrayList<>(); JSONArray services = PALHost.array(data, "services");
            for (int i=0;i<services.length();i++) filters.add(new ScanFilter.Builder().setServiceUuid(new ParcelUuid(uuid(services.getString(i)))).build());
            scanning = true; adapter.getBluetoothLeScanner().startScan(filters, new ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build(), scanCallback); return PALHost.result(PALHost.SUCCESS);
        }
        if (op.equals("bt.stopScan")) { stopScan(); return PALHost.result(PALHost.SUCCESS); }
        if (op.equals("bt.publish")) return publish(data);
        if (op.equals("bt.unpublish")) { unpublish(); return PALHost.result(PALHost.SUCCESS); }
        if (op.equals("bt.advertise")) return advertise(data);
        if (op.equals("bt.stopAdvertise")) { stopAdvertising(); return PALHost.result(PALHost.SUCCESS); }
        if (op.equals("bt.respond")) return respond(data);
        if (op.equals("bt.notify")) return notifyValue(data);
        String device = data.getString("device"), request = data.optString("request");
        if (op.equals("bt.connect")) {
            Session session = new Session(device, request);
            if (connections.putIfAbsent(device, session) != null) return PALHost.result(PALHost.INVALID);
            try { session.gatt = adapter.getRemoteDevice(device).connectGatt(PALHost.context, false, session, BluetoothDevice.TRANSPORT_LE); }
            catch (RuntimeException failure) { connections.remove(device); return PALHost.result(PALHost.UNAVAILABLE); }
            if (session.gatt == null) { connections.remove(device); return PALHost.result(PALHost.UNAVAILABLE); }
            return PALHost.result(PALHost.SUCCESS);
        }
        Session session = connections.get(device);
        if (session == null && op.equals("bt.mtu") && AndroidGATTServer.mtu(device) > 0) return PALHost.result(PALHost.SUCCESS, "length", AndroidGATTServer.mtu(device) - 3);
        if (session == null || session.gatt == null) return PALHost.result(PALHost.UNAVAILABLE);
        BluetoothGatt gatt = session.gatt;
        if (op.equals("bt.disconnect")) { gatt.disconnect(); return PALHost.result(PALHost.SUCCESS); }
        if (op.equals("bt.mtu")) return PALHost.result(PALHost.SUCCESS, "length", Math.max(0, session.mtu - 3));
        if (!session.connected) return PALHost.result(PALHost.UNAVAILABLE);
        if (op.equals("bt.services")) {
            if (!session.begin("services", request, null)) return PALHost.result(PALHost.UNAVAILABLE);
            if (!gatt.discoverServices()) { session.finish("services"); return PALHost.result(PALHost.UNAVAILABLE); }
            return PALHost.result(PALHost.SUCCESS);
        }
        if (op.equals("bt.characteristics")) {
            String id = data.getString("service"); BluetoothGattService service = gatt.getService(uuid(id));
            JSONArray ids = new JSONArray(), properties = new JSONArray();
            if (service != null) for (BluetoothGattCharacteristic attribute : service.getCharacteristics()) { ids.put(attribute.getUuid().toString()); properties.put(attribute.getProperties()); }
            PALHost.emit("bt.characteristics", "request", request, "device", device, "service", id, "status", service != null ? PALHost.SUCCESS : PALHost.UNAVAILABLE, "characteristics", ids, "properties", properties);
            return PALHost.result(PALHost.SUCCESS);
        }
        String attribute = data.getString("characteristic"); BluetoothGattCharacteristic characteristic = session.characteristic(uuid(attribute));
        if (characteristic == null) return PALHost.result(PALHost.UNAVAILABLE);
        switch (op) {
            case "bt.read":
                if (!session.begin("read", request, attribute)) return PALHost.result(PALHost.UNAVAILABLE);
                if (!gatt.readCharacteristic(characteristic)) { session.finish("read"); return PALHost.result(PALHost.UNAVAILABLE); }
                return PALHost.result(PALHost.SUCCESS);
            case "bt.write": {
                boolean response = data.getBoolean("response"); String kind = response ? "write" : "writeWithoutResponse";
                if (!session.begin(kind, request, attribute)) return PALHost.result(PALHost.UNAVAILABLE);
                int type = response ? BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT : BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE;
                byte[] bytes = PALHost.unbase64(data); boolean ok;
                if (Build.VERSION.SDK_INT >= 33) ok = gatt.writeCharacteristic(characteristic, bytes, type) == BluetoothStatusCodes.SUCCESS;
                else { characteristic.setWriteType(type); characteristic.setValue(bytes); ok = gatt.writeCharacteristic(characteristic); }
                if (!ok) { session.finish(kind); return PALHost.result(PALHost.UNAVAILABLE); }
                return PALHost.result(PALHost.SUCCESS);
            }
            case "bt.notifications": {
                BluetoothGattDescriptor descriptor = characteristic.getDescriptor(CCCD); boolean enabled = data.getBoolean("enabled");
                if (descriptor == null || !session.begin("descriptor", request, attribute)) return PALHost.result(PALHost.UNAVAILABLE);
                byte[] bytes = !enabled ? BluetoothGattDescriptor.DISABLE_NOTIFICATION_VALUE : ((characteristic.getProperties() & BluetoothGattCharacteristic.PROPERTY_NOTIFY) != 0 ? BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE : BluetoothGattDescriptor.ENABLE_INDICATION_VALUE);
                boolean ok = gatt.setCharacteristicNotification(characteristic, enabled);
                if (ok && Build.VERSION.SDK_INT >= 33) ok = gatt.writeDescriptor(descriptor, bytes) == BluetoothStatusCodes.SUCCESS;
                else if (ok) { descriptor.setValue(bytes); ok = gatt.writeDescriptor(descriptor); }
                if (!ok) { session.finish("descriptor"); return PALHost.result(PALHost.UNAVAILABLE); }
                return PALHost.result(PALHost.SUCCESS);
            }
            default: return PALHost.result(PALHost.UNSUPPORTED);
        }
    }
    private static void stopScan() { if (scanning) { scanning = false; BluetoothAdapter adapter = PALHost.bluetoothAdapter(); if (adapter != null && adapter.getBluetoothLeScanner() != null) adapter.getBluetoothLeScanner().stopScan(scanCallback); } }
    private static final class ServerRequest {
        final BluetoothDevice central; final int request, offset; final boolean response;
        ServerRequest(BluetoothDevice central, int request, int offset, boolean response) { this.central = central; this.request = request; this.offset = offset; this.response = response; }
    }
    private static String queueRequest(BluetoothDevice central, int request, int offset, boolean response) {
        String id = Long.toString(nextServerRequest.incrementAndGet());
        ServerRequest value = new ServerRequest(central, request, offset, response);
        serverRequests.put(id, value);
        PALHost.main.postDelayed(() -> { if (serverRequests.remove(id, value) && value.response && server != null) server.sendResponse(value.central, value.request, BluetoothGatt.GATT_FAILURE, value.offset, null); }, 10000);
        return id;
    }
    private static final BluetoothGattServerCallback serverCallback = new BluetoothGattServerCallback() {
        @Override public void onServiceAdded(int code, BluetoothGattService service) { synchronized (pendingServices) { if (!publishing) return; if (code != BluetoothGatt.GATT_SUCCESS) finishPublish(PALHost.UNAVAILABLE); else addNextService(); } }
        @Override public void onConnectionStateChange(BluetoothDevice central, int status, int newState) {
            String device = central.getAddress();
            if (newState == BluetoothProfile.STATE_CONNECTED) centrals.put(device, central);
            else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                centrals.remove(device); for (Map<String, Boolean> set : subscriptions.values()) set.remove(device);
                synchronized (notifications) {
                    notifications.removeIf(item -> item.central.equals(central));
                    if (sending != null && sending.central.equals(central)) { sending = null; sendNextNotification(); }
                }
                PALHost.emit("bt.serverDisconnected", "device", device);
            }
        }
        @Override public void onCharacteristicReadRequest(BluetoothDevice central, int request, int offset, BluetoothGattCharacteristic characteristic) {
            String id = queueRequest(central, request, offset, true);
            PALHost.emit("bt.serverRead", "id", id, "device", central.getAddress(), "characteristic", characteristic.getUuid().toString());
        }
        @Override public void onCharacteristicWriteRequest(BluetoothDevice central, int request, BluetoothGattCharacteristic characteristic, boolean prepared, boolean response, int offset, byte[] value) {
            if (prepared || offset != 0) { if (response && server != null) server.sendResponse(central, request, BluetoothGatt.GATT_REQUEST_NOT_SUPPORTED, offset, null); return; }
            String id = queueRequest(central, request, offset, response);
            PALHost.emit("bt.serverWrite", "id", id, "device", central.getAddress(), "characteristic", characteristic.getUuid().toString(), "data", PALHost.base64(value));
        }
        @Override public void onDescriptorReadRequest(BluetoothDevice central, int request, int offset, BluetoothGattDescriptor descriptor) {
            if (server == null) return;
            if (!CCCD.equals(descriptor.getUuid()) || offset != 0) { server.sendResponse(central, request, BluetoothGatt.GATT_REQUEST_NOT_SUPPORTED, offset, null); return; }
            Map<String, Boolean> set = subscriptions.get(descriptor.getCharacteristic().getUuid().toString());
            Boolean indication = set == null ? null : set.get(central.getAddress());
            byte[] value = indication == null ? BluetoothGattDescriptor.DISABLE_NOTIFICATION_VALUE : indication ? BluetoothGattDescriptor.ENABLE_INDICATION_VALUE : BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE;
            server.sendResponse(central, request, BluetoothGatt.GATT_SUCCESS, 0, value);
        }
        @Override public void onDescriptorWriteRequest(BluetoothDevice central, int request, BluetoothGattDescriptor descriptor, boolean prepared, boolean response, int offset, byte[] value) {
            if (server == null) return;
            boolean enabled = Arrays.equals(value, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE) || Arrays.equals(value, BluetoothGattDescriptor.ENABLE_INDICATION_VALUE);
            boolean valid = CCCD.equals(descriptor.getUuid()) && !prepared && offset == 0 && (enabled || Arrays.equals(value, BluetoothGattDescriptor.DISABLE_NOTIFICATION_VALUE));
            if (valid) {
                String id = descriptor.getCharacteristic().getUuid().toString();
                Map<String, Boolean> set = subscriptions.computeIfAbsent(id, key -> new ConcurrentHashMap<>());
                if (enabled) set.put(central.getAddress(), Arrays.equals(value, BluetoothGattDescriptor.ENABLE_INDICATION_VALUE)); else set.remove(central.getAddress());
                PALHost.emit("bt.subscription", "device", central.getAddress(), "characteristic", id, "subscribed", enabled);
            }
            if (response) server.sendResponse(central, request, valid ? BluetoothGatt.GATT_SUCCESS : BluetoothGatt.GATT_REQUEST_NOT_SUPPORTED, offset, null);
        }
        @Override public void onNotificationSent(BluetoothDevice central, int status) {
            synchronized (notifications) {
                if (sending != null && sending.central.equals(central)) { sending = null; sendNextNotification(); }
            }
        }
        @Override public void onExecuteWrite(BluetoothDevice central, int request, boolean execute) { if (server != null) server.sendResponse(central, request, BluetoothGatt.GATT_REQUEST_NOT_SUPPORTED, 0, null); }
    };
    private static JSONObject publish(JSONObject data) throws JSONException {
        synchronized (pendingServices) {
            if (publishing) return PALHost.result(PALHost.UNAVAILABLE);
            unpublish(); JSONArray services = PALHost.array(data, "services");
            ArrayDeque<BluetoothGattService> definitions = new ArrayDeque<>(); Set<UUID> ids = new HashSet<>();
            for (int i=0;i<services.length();i++) {
                JSONObject definition = services.getJSONObject(i);
                BluetoothGattService service = new BluetoothGattService(uuid(definition.getString("uuid")), definition.getBoolean("primary") ? BluetoothGattService.SERVICE_TYPE_PRIMARY : BluetoothGattService.SERVICE_TYPE_SECONDARY);
                JSONArray attributes = definition.getJSONArray("characteristics");
                for (int j=0;j<attributes.length();j++) {
                    JSONObject attribute = attributes.getJSONObject(j); UUID id = uuid(attribute.getString("uuid"));
                    if (!ids.add(id)) return PALHost.result(PALHost.UNSUPPORTED); // v1 addresses attributes by UUID alone.
                    int properties = attribute.getInt("properties"), permissions = 0;
                    if ((properties & BluetoothGattCharacteristic.PROPERTY_READ) != 0) permissions |= BluetoothGattCharacteristic.PERMISSION_READ;
                    if ((properties & (BluetoothGattCharacteristic.PROPERTY_WRITE | BluetoothGattCharacteristic.PROPERTY_WRITE_NO_RESPONSE)) != 0) permissions |= BluetoothGattCharacteristic.PERMISSION_WRITE;
                    BluetoothGattCharacteristic characteristic = new BluetoothGattCharacteristic(id, properties, permissions);
                    if ((properties & (BluetoothGattCharacteristic.PROPERTY_NOTIFY | BluetoothGattCharacteristic.PROPERTY_INDICATE)) != 0) characteristic.addDescriptor(new BluetoothGattDescriptor(CCCD, BluetoothGattDescriptor.PERMISSION_READ | BluetoothGattDescriptor.PERMISSION_WRITE));
                    service.addCharacteristic(characteristic);
                }
                definitions.add(service);
            }
            server = PALHost.context.getSystemService(BluetoothManager.class).openGattServer(PALHost.context, serverCallback);
            if (server == null) return PALHost.result(PALHost.UNAVAILABLE);
            pendingServices.addAll(definitions); publishToken = data.getString("request"); publishing = true; addNextService(); return PALHost.result(PALHost.SUCCESS);
        }
    }
    private static void addNextService() {
        BluetoothGattService next = pendingServices.poll();
        if (next == null) finishPublish(PALHost.SUCCESS);
        else if (server == null || !server.addService(next)) finishPublish(PALHost.UNAVAILABLE);
    }
    private static void finishPublish(int status) { String request = publishToken; publishing = false; pendingServices.clear(); publishToken = null; if (request != null) PALHost.emit("bt.published", "request", request, "status", status); if (status != PALHost.SUCCESS && server != null) { server.close(); server = null; } }
    private static void unpublish() { synchronized (pendingServices) { stopAdvertising(); if (publishing) finishPublish(PALHost.UNAVAILABLE); if (server != null) { server.close(); server = null; } subscriptions.clear(); centrals.clear(); serverRequests.clear(); synchronized (notifications) { notifications.clear(); sending = null; } } }
    private static JSONObject respond(JSONObject data) throws JSONException {
        ServerRequest value = serverRequests.remove(data.getString("id")); if (value == null || server == null) return PALHost.result(PALHost.UNAVAILABLE);
        if (!value.response) return PALHost.result(PALHost.SUCCESS);
        byte[] bytes = PALHost.unbase64(data); boolean accepted = data.getBoolean("accepted");
        int status = accepted ? BluetoothGatt.GATT_SUCCESS : BluetoothGatt.GATT_FAILURE;
        if (value.offset > bytes.length) status = BluetoothGatt.GATT_INVALID_OFFSET;
        byte[] slice = value.offset <= bytes.length ? Arrays.copyOfRange(bytes, value.offset, bytes.length) : null;
        return PALHost.result(server.sendResponse(value.central, value.request, status, value.offset, slice) ? PALHost.SUCCESS : PALHost.UNAVAILABLE);
    }
    private static JSONObject notifyValue(JSONObject data) throws JSONException {
        BluetoothGattServer current = server; if (current == null) return PALHost.result(PALHost.UNAVAILABLE);
        UUID id = uuid(data.getString("characteristic")); BluetoothGattCharacteristic characteristic = null;
        for (BluetoothGattService service : current.getServices()) { BluetoothGattCharacteristic match = service.getCharacteristic(id); if (match != null) characteristic = match; }
        if (characteristic == null) return PALHost.result(PALHost.INVALID);
        Map<String, Boolean> set = subscriptions.get(id.toString());
        if (set == null) return PALHost.result(PALHost.SUCCESS);
        byte[] bytes = PALHost.unbase64(data);
        synchronized (notifications) {
            if (notifications.size() + set.size() > 256) return PALHost.result(PALHost.UNAVAILABLE);
            for (Map.Entry<String, Boolean> entry : set.entrySet()) {
                BluetoothDevice central = centrals.get(entry.getKey());
                if (central != null) notifications.add(new ServerNotification(central, characteristic, entry.getValue(), bytes));
            }
            sendNextNotification();
        }
        return PALHost.result(PALHost.SUCCESS);
    }
    /** Android requires waiting for onNotificationSent before sending the next notification. */
    private static void sendNextNotification() {
        if (sending != null || server == null) return;
        while (!notifications.isEmpty()) {
            ServerNotification next = notifications.remove();
            if (!centrals.containsKey(next.central.getAddress())) continue;
            boolean accepted;
            if (Build.VERSION.SDK_INT >= 33) accepted = server.notifyCharacteristicChanged(next.central, next.characteristic, next.indication, next.bytes) == BluetoothStatusCodes.SUCCESS;
            else { next.characteristic.setValue(next.bytes); accepted = server.notifyCharacteristicChanged(next.central, next.characteristic, next.indication); }
            if (accepted) { sending = next; return; }
        }
    }
    private static final AdvertiseCallback advertiseCallback = new AdvertiseCallback() { @Override public void onStartFailure(int code) { advertising = false; } };
    private static JSONObject advertise(JSONObject data) throws JSONException {
        BluetoothAdapter adapter = PALHost.bluetoothAdapter(); BluetoothLeAdvertiser advertiser = adapter.getBluetoothLeAdvertiser();
        if (advertiser == null || publishing || server == null && !AndroidGATTServer.active()) return PALHost.result(PALHost.UNAVAILABLE);
        String name = data.optString("name"); if (!name.isEmpty() && !name.equals(adapter.getName())) return PALHost.result(PALHost.UNSUPPORTED);
        stopAdvertising(); AdvertiseData.Builder builder = new AdvertiseData.Builder().setIncludeDeviceName(!name.isEmpty());
        JSONArray services = PALHost.array(data, "services"); for (int i=0;i<services.length();i++) builder.addServiceUuid(new ParcelUuid(uuid(services.getString(i))));
        advertising = true; advertiser.startAdvertising(new AdvertiseSettings.Builder().setConnectable(true).build(), builder.build(), advertiseCallback); return PALHost.result(PALHost.SUCCESS);
    }
    private static void stopAdvertising() { if (advertising) { advertising = false; BluetoothLeAdvertiser advertiser = PALHost.bluetoothAdapter().getBluetoothLeAdvertiser(); if (advertiser != null) advertiser.stopAdvertising(advertiseCallback); } }
    static void shutdown() { AndroidGATTClient.stop(); try { stopScan(); unpublish(); for (Session session : connections.values()) if (session.gatt != null) session.gatt.close(); } catch (SecurityException ignored) { } finally { connections.clear(); } }
}
