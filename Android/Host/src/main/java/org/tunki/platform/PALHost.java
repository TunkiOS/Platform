package org.tunki.platform;

import android.Manifest;
import android.app.Activity;
import android.app.NotificationManager;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;
import java.io.File;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.concurrent.ConcurrentLinkedQueue;

/** Narrow framework bridge used through SwiftJava. The concurrent event queue
 * owns copied payloads; the native PAL drains it on its own thread. */
public final class PALHost {
    static final int SUCCESS = 0, UNSUPPORTED = 1, INVALID = 2, NO_MEMORY = 3, UNAVAILABLE = 4;
    static volatile Activity activity;
    static volatile Context context;
    static final Handler main = new Handler(Looper.getMainLooper());
    private static final ConcurrentLinkedQueue<String> events = new ConcurrentLinkedQueue<>();
    private static final ArrayDeque<Integer> permissionQueue = new ArrayDeque<>();
    private static Integer pendingPermission;
    static final int PERMISSION_CODE = 0x544b;
    private static native void signal();
    private PALHost() {}

    private static final LinkedHashSet<Activity> hosts = new LinkedHashSet<>();
    private static final LinkedHashSet<Activity> resumed = new LinkedHashSet<>();
    private static Activity focused;
    private static void selectActivity() {
        if (focused != null && hosts.contains(focused) && !focused.isFinishing()) { activity = focused; return; }
        Activity selected = null;
        for (Activity host : resumed) if (!host.isFinishing()) selected = host;
        if (selected == null) for (Activity host : hosts) if (!host.isFinishing()) selected = host;
        activity = selected;
    }
    static void attach(Activity host) { context = host.getApplicationContext(); hosts.add(host); selectActivity(); }
    static void detach(Activity host) { hosts.remove(host); resumed.remove(host); if (focused == host) focused = null; selectActivity(); }
    static void resume(Activity host) { resumed.remove(host); resumed.add(host); selectActivity(); }
    static void pause(Activity host) { resumed.remove(host); if (focused == host) focused = null; selectActivity(); }
    static void focus(Activity host, boolean value) { if (value) focused = host; else if (focused == host) focused = null; selectActivity(); }
    public static Context applicationContext() { return context; }
    public static WifiManager wifiManager() { return context == null ? null : context.getSystemService(WifiManager.class); }
    public static BluetoothAdapter bluetoothAdapter() {
        BluetoothManager manager = context == null ? null : context.getSystemService(BluetoothManager.class);
        return manager == null ? null : manager.getAdapter();
    }
    static JSONObject object(Object... values) {
        JSONObject result = new JSONObject();
        try { for (int i = 0; i + 1 < values.length; i += 2) result.put((String) values[i], values[i+1]); }
        catch (JSONException error) { throw new IllegalArgumentException(error); }
        return result;
    }
    static JSONObject result(int status, Object... values) {
        JSONObject result = object(values);
        try { result.put("status", status); } catch (JSONException impossible) { throw new IllegalStateException(impossible); }
        return result;
    }
    static void emit(String event, Object... values) {
        JSONObject result = object(values);
        try { result.put("event", event); } catch (JSONException impossible) { throw new IllegalStateException(impossible); }
        events.add(result.toString());
        try { signal(); } catch (UnsatisfiedLinkError ignored) { /* the PAL has not loaded yet */ }
    }
    public static String nextEvent() { String event = events.poll(); return event == null ? "" : event; }
    static void background(boolean value) { emit("background", "value", value ? 1 : 0); if (!value) { emit("desktop.appearance"); AndroidFileMedia.foreground(); } }
    static void receiveIntent(Intent intent) {
        if (intent == null) return;
        DeviceServices.receiveIntent(intent);
        if (intent.getData() != null) emit("openURL", "url", intent.getData().toString());
    }
    static boolean activityResult(int code, int result, Intent data) {
        return AndroidFileMedia.activityResult(code, result, data) || AndroidWiFi.activityResult(code, result, data) || DeviceServices.activityResult(code, result, data);
    }
    public static String command(String request) {
        try {
            JSONObject data = new JSONObject(request);
            String op = data.getString("op");
            if (context == null) return result(UNAVAILABLE).toString();
            switch (op) {
                case "initialize":
                    File storage = new File(context.getNoBackupFilesDir(), "tunki-platform");
                    if (!storage.isDirectory() && !storage.mkdirs()) return result(UNAVAILABLE).toString();
                    if (data.optBoolean("wifi")) AndroidWiFi.initialize();
                    return result(SUCCESS, "storage", storage.getAbsolutePath()).toString();
                case "shutdown":
                    AndroidWiFi.shutdown(); AndroidBluetooth.shutdown(); AndroidBluetoothClassic.shutdown(); AndroidGATTServer.shutdown(); AndroidLEChannels.shutdown(); SocketStream.shutdown(); DeviceServices.shutdown(); AndroidFileMedia.shutdown(); events.clear(); return result(SUCCESS).toString();
                case "permissionStatus": return result(SUCCESS, "state", permissionStatus(data.getInt("permission"))).toString();
                case "permissionRequest":
                    int permission = data.getInt("permission");
                    if (permissionStatus(permission) == 3) return result(UNSUPPORTED).toString();
                    if (activity == null) return result(UNAVAILABLE).toString();
                    main.post(() -> { permissionQueue.add(permission); askNext(); }); return result(SUCCESS).toString();
                default:
                    if (op.startsWith("wifi.")) return AndroidWiFi.command(op, data).toString();
                    if (op.startsWith("bt.")) return AndroidBluetooth.command(op, data).toString();
                    if (op.startsWith("gatt.")) return AndroidGATTClient.command(op, data).toString();
                    if (op.startsWith("gatts.")) return AndroidGATTServer.command(op, data).toString();
                    if (op.startsWith("lec.")) return AndroidLEChannels.command(op, data).toString();
                    if (op.startsWith("btc.")) return AndroidBluetoothClassic.command(op, data).toString();
                    if (op.startsWith("files.") || op.startsWith("library.")) return AndroidFileMedia.command(op, data).toString();
                    return DeviceServices.command(op, data).toString();
            }
        } catch (SecurityException error) { return result(UNAVAILABLE).toString(); }
          catch (JSONException | IllegalArgumentException error) { return result(INVALID).toString(); }
          catch (Exception error) { Log.w("TunkiPlatform", "Platform service failed: " + error.getClass().getSimpleName()); return result(UNAVAILABLE).toString(); }
    }
    static boolean granted(String name) { return context != null && context.checkSelfPermission(name) == PackageManager.PERMISSION_GRANTED; }
    private static String[] permissions(int type) {
        switch (type) {
            case 0: return new String[]{Manifest.permission.ACCESS_FINE_LOCATION, Manifest.permission.ACCESS_COARSE_LOCATION};
            case 1: return new String[]{Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT, Manifest.permission.BLUETOOTH_ADVERTISE};
            case 2: return Build.VERSION.SDK_INT >= 33 ? new String[]{"android.permission.POST_NOTIFICATIONS"} : new String[]{};
            case 3: return new String[]{Manifest.permission.CAMERA};
            case 4: return new String[]{Manifest.permission.RECORD_AUDIO};
            case 5: return new String[]{Manifest.permission.READ_CONTACTS};
            case 6: return new String[]{Manifest.permission.READ_CALENDAR};
            case 7: return Build.VERSION.SDK_INT >= 33 ? new String[]{"android.permission.READ_MEDIA_IMAGES", "android.permission.READ_MEDIA_VIDEO"} : new String[]{Manifest.permission.READ_EXTERNAL_STORAGE};
            case 8: return new String[]{};
            case 9: return Build.VERSION.SDK_INT >= 37 && context.getApplicationInfo().targetSdkVersion >= 37 ? new String[]{"android.permission.ACCESS_LOCAL_NETWORK"} : new String[]{};
            case 10: return Build.VERSION.SDK_INT >= 33 ? new String[]{"android.permission.NEARBY_WIFI_DEVICES"} : new String[]{Manifest.permission.ACCESS_FINE_LOCATION};
            default: return null;
        }
    }
    static int permissionStatus(int type) {
        String[] names = permissions(type); if (names == null) return 3;
        if (type == 0 && (granted(Manifest.permission.ACCESS_FINE_LOCATION) || granted(Manifest.permission.ACCESS_COARSE_LOCATION))) return 2;
        if (type == 2 && Build.VERSION.SDK_INT < 33 && !context.getSystemService(NotificationManager.class).areNotificationsEnabled()) return 1;
        boolean missing = false;
        for (String name : names) if (!granted(name)) missing = true;
        if (!missing) return 2;
        return context.getSharedPreferences("tkp-permissions", Context.MODE_PRIVATE).getBoolean("asked" + type, false) ? 1 : 0;
    }
    private static void askNext() {
        if (pendingPermission != null || permissionQueue.isEmpty()) return;
        int type = permissionQueue.remove(); int status = permissionStatus(type);
        if (status != 0 || activity == null) { emit("permission", "permission", type, "state", status); askNext(); return; }
        String[] names = permissions(type);
        if (names == null || names.length == 0) { emit("permission", "permission", type, "state", permissionStatus(type)); askNext(); return; }
        pendingPermission = type;
        context.getSharedPreferences("tkp-permissions", Context.MODE_PRIVATE).edit().putBoolean("asked" + type, true).apply();
        activity.requestPermissions(names, PERMISSION_CODE);
    }
    static void permissionResult(int code) {
        if (AndroidFileMedia.permissionResult(code)) return;
        if (code != PERMISSION_CODE || pendingPermission == null) return;
        int type = pendingPermission; pendingPermission = null;
        emit("permission", "permission", type, "state", permissionStatus(type)); askNext();
    }
    static JSONArray array(JSONObject request, String key) { JSONArray array = request.optJSONArray(key); return array == null ? new JSONArray() : array; }
    static String base64(byte[] data) { return android.util.Base64.encodeToString(data == null ? new byte[0] : data, android.util.Base64.NO_WRAP); }
    static byte[] unbase64(JSONObject data) { return android.util.Base64.decode(data.optString("data"), android.util.Base64.DEFAULT); }
}
