package org.tunki.platform;

import android.Manifest;
import android.app.*;
import android.content.*;
import android.content.res.AssetFileDescriptor;
import android.content.res.Configuration;
import android.hardware.*;
import android.location.*;
import android.media.MediaMetadata;
import android.media.session.MediaSession;
import android.media.session.PlaybackState;
import android.net.Uri;
import android.net.nsd.*;
import android.os.*;
import android.provider.Settings;
import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;
import android.system.Os;
import android.system.OsConstants;
import android.view.WindowManager;
import android.webkit.MimeTypeMap;
import org.json.*;
import java.nio.ByteBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import java.security.MessageDigest;
import javax.crypto.Cipher;
import javax.crypto.KeyGenerator;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;
import java.util.*;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;

final class DeviceServices {
    private static final AtomicInteger nextDialog = new AtomicInteger(1000), nextNotification = new AtomicInteger(1);
    private static final AtomicLong nextInhibit = new AtomicLong(1);
    private static final Map<Integer,String> dialogs = new ConcurrentHashMap<>();
    private static final Map<String,Integer> notificationIds = new ConcurrentHashMap<>();
    private static final Set<Long> inhibits = ConcurrentHashMap.newKeySet();
    private static final Map<Integer, SensorEventListener> sensorListeners = new ConcurrentHashMap<>();
    private static volatile LocationListener locationListener;
    private static volatile MediaSession media;
    private static volatile NsdManager.RegistrationListener registration;
    private static volatile JSONObject lastService;
    private static final String KEY_ALIAS = "org.tunki.platform.secrets.v1";
    static JSONObject command(String op, JSONObject data) throws Exception {
        switch (op) {
            case "desktop.scheme": return PALHost.result(PALHost.SUCCESS, "value", (PALHost.context.getResources().getConfiguration().uiMode & Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES ? 2 : 1);
            case "desktop.contrast": return PALHost.result(PALHost.SUCCESS, "value", Settings.Secure.getInt(PALHost.context.getContentResolver(), "high_text_contrast_enabled", 0) != 0);
            case "desktop.motion": return PALHost.result(PALHost.SUCCESS, "value", Settings.Global.getFloat(PALHost.context.getContentResolver(), Settings.Global.ANIMATOR_DURATION_SCALE, 1) == 0);
            case "desktop.accent": {
                Activity activity = PALHost.activity; if (activity == null) return PALHost.result(PALHost.UNAVAILABLE);
                android.util.TypedValue value = new android.util.TypedValue();
                if (!activity.getTheme().resolveAttribute(android.R.attr.colorAccent, value, true)) return PALHost.result(PALHost.UNAVAILABLE);
                return PALHost.result(PALHost.SUCCESS, "value", value.data & 0xFFFFFF);
            }
            case "desktop.battery": {
                Intent battery = PALHost.context.registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
                if (battery == null) return PALHost.result(PALHost.UNAVAILABLE);
                int level = battery.getIntExtra(BatteryManager.EXTRA_LEVEL, -1), scale = battery.getIntExtra(BatteryManager.EXTRA_SCALE, -1);
                return PALHost.result(PALHost.SUCCESS, "level", level < 0 || scale <= 0 ? -1 : ((double)level / scale), "onBattery", battery.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) == 0);
            }
            case "desktop.inhibit": {
                Activity activity = PALHost.activity; if (activity == null) return PALHost.result(PALHost.UNAVAILABLE);
                if ((data.getInt("what") & ~5) != 0 || data.getInt("what") == 0) return PALHost.result(PALHost.UNSUPPORTED);
                long token = nextInhibit.getAndIncrement(); inhibits.add(token); updateInhibition(); return PALHost.result(PALHost.SUCCESS, "token", Long.toString(token));
            }
            case "desktop.uninhibit": inhibits.remove(Long.parseLong(data.getString("token"))); updateInhibition(); return PALHost.result(PALHost.SUCCESS);
            case "desktop.open": case "desktop.save": return dialog(op, data);
            case "desktop.url": {
                Activity activity = PALHost.activity; if (activity == null) return PALHost.result(PALHost.UNAVAILABLE);
                Intent intent = new Intent(Intent.ACTION_VIEW, Uri.parse(data.getString("url"))).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                if (intent.resolveActivity(activity.getPackageManager()) == null) return PALHost.result(PALHost.UNAVAILABLE);
                activity.runOnUiThread(() -> { try { activity.startActivity(intent); } catch (ActivityNotFoundException ignored) {} }); return PALHost.result(PALHost.SUCCESS);
            }
            case "desktop.notify": return notification(data);
            case "desktop.closeNotification": {
                Integer id = notificationIds.remove(data.getString("identifier"));
                if (id != null) PALHost.context.getSystemService(NotificationManager.class).cancel(id); return PALHost.result(PALHost.SUCCESS);
            }
            case "desktop.nowPlaying": return nowPlaying(data);
            case "desktop.clearPlaying": if (media != null) { media.release(); media = null; } return PALHost.result(PALHost.SUCCESS);
            case "file.open": return fileOpen(data);
            case "file.retain": case "file.release": {
                Uri uri = Uri.parse(data.getString("url")); int mode = data.getInt("mode"); int flags = mode == 0 ? Intent.FLAG_GRANT_READ_URI_PERMISSION : mode == 1 ? Intent.FLAG_GRANT_WRITE_URI_PERMISSION : Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION;
                if (op.equals("file.retain")) PALHost.context.getContentResolver().takePersistableUriPermission(uri, flags);
                else PALHost.context.getContentResolver().releasePersistableUriPermission(uri, flags);
                return PALHost.result(PALHost.SUCCESS);
            }
            case "secret.set": case "secret.copy": case "secret.remove": return secret(op, data);
            case "location.start": return locationStart(data);
            case "location.stop": stopLocation(); return PALHost.result(PALHost.SUCCESS);
            case "sensor.has": return PALHost.result(PALHost.SUCCESS, "value", sensor(data.getInt("kind")) != null);
            case "sensor.start": return sensorStart(data);
            case "sensor.stop": stopSensor(data.getInt("kind")); return PALHost.result(PALHost.SUCCESS);
            case "nsd.register": case "nsd.update": case "nsd.stop": return nsd(op, data);
            case "accessibility.start": case "accessibility.active": case "accessibility.tree": case "accessibility.focus": case "accessibility.announce": case "accessibility.stop": return AndroidAccessibility.command(op, data);
            default: if (op.startsWith("midi.")) return AndroidMIDI.command(op, data);
                return PALHost.result(PALHost.UNSUPPORTED);
        }
    }
    private static void updateInhibition() { Activity activity = PALHost.activity; if (activity != null) activity.runOnUiThread(() -> { if (inhibits.isEmpty()) activity.getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON); else activity.getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON); }); }
    private static JSONObject dialog(String op, JSONObject data) throws JSONException {
        Activity activity = PALHost.activity; if (activity == null) return PALHost.result(PALHost.UNAVAILABLE);
        Intent intent;
        if (op.equals("desktop.save")) { intent = new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("application/octet-stream").addCategory(Intent.CATEGORY_OPENABLE); intent.putExtra(Intent.EXTRA_TITLE, data.optString("suggested")); }
        else if (data.optBoolean("directories")) intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        else {
            intent = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*").addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_ALLOW_MULTIPLE, data.optBoolean("multiple"));
            JSONArray types = PALHost.array(data, "types"); ArrayList<String> mime = new ArrayList<>();
            for (int i = 0; i < types.length(); i++) { String value = types.optString(i); String type = value.contains("/") ? value : MimeTypeMap.getSingleton().getMimeTypeFromExtension(value.replace("*.", "").replace(".", "")); if (type != null) mime.add(type); }
            if (!mime.isEmpty()) intent.putExtra(Intent.EXTRA_MIME_TYPES, mime.toArray(new String[0]));
        }
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        int code = nextDialog.getAndIncrement() & 0x7fff; String request = data.getString("request"); if (dialogs.putIfAbsent(code, request) != null) return PALHost.result(PALHost.UNAVAILABLE);
        activity.runOnUiThread(() -> { try { activity.startActivityForResult(intent, code); } catch (ActivityNotFoundException failure) { dialogs.remove(code); PALHost.emit("desktop.dialog", "request", request, "status", PALHost.UNAVAILABLE, "paths", new JSONArray()); } });
        return PALHost.result(PALHost.SUCCESS);
    }
    static boolean activityResult(int code, int result, Intent data) {
        String request = dialogs.remove(code); if (request == null) return false;
        JSONArray paths = new JSONArray();
        if (result == Activity.RESULT_OK && data != null) {
            if (data.getClipData() != null) for (int i=0;i<data.getClipData().getItemCount();i++) { Uri uri = data.getClipData().getItemAt(i).getUri(); if (uri != null) paths.put(uri.toString()); }
            else if (data.getData() != null) paths.put(data.getData().toString());
        }
        PALHost.emit("desktop.dialog", "request", request, "status", PALHost.SUCCESS, "paths", paths); return true;
    }
    private static JSONObject fileOpen(JSONObject data) throws Exception {
        Uri uri = Uri.parse(data.getString("url")); int mode = data.getInt("mode");
        if (!"content".equals(uri.getScheme()) && !"file".equals(uri.getScheme())) return PALHost.result(PALHost.INVALID);
        if (mode < 0 || mode > 2) return PALHost.result(PALHost.INVALID);
        AssetFileDescriptor asset = PALHost.context.getContentResolver().openAssetFileDescriptor(uri, mode == 0 ? "r" : mode == 1 ? "wt" : "rw");
        if (asset == null) return PALHost.result(PALHost.UNAVAILABLE);
        long offset = asset.getStartOffset(), length = asset.getLength();
        ParcelFileDescriptor fd = asset.getParcelFileDescriptor(); boolean seekable;
        try { Os.lseek(fd.getFileDescriptor(), 0, OsConstants.SEEK_CUR); seekable = true; } catch (android.system.ErrnoException failure) { seekable = false; }
        if (offset != 0 && !seekable) { asset.close(); return PALHost.result(PALHost.UNSUPPORTED); }
        if (seekable) Os.lseek(fd.getFileDescriptor(), offset, OsConstants.SEEK_SET);
        return PALHost.result(PALHost.SUCCESS, "descriptor", fd.detachFd(), "offset", offset, "length", length, "seekable", seekable);
    }
    private static synchronized SecretKey key() throws Exception {
        KeyStore store = KeyStore.getInstance("AndroidKeyStore"); store.load(null);
        if (store.containsAlias(KEY_ALIAS)) return (SecretKey)store.getKey(KEY_ALIAS, null);
        KeyGenerator generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore");
        generator.init(new KeyGenParameterSpec.Builder(KEY_ALIAS, KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT).setBlockModes(KeyProperties.BLOCK_MODE_GCM).setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE).build());
        return generator.generateKey();
    }
    private static synchronized JSONObject secret(String op, JSONObject data) throws Exception {
        String service = data.getString("service"), account = data.getString("account");
        byte[] aad = (service.length() + ":" + service + account).getBytes(java.nio.charset.StandardCharsets.UTF_8);
        String id = PALHost.base64(MessageDigest.getInstance("SHA-256").digest(aad));
        SharedPreferences prefs = PALHost.context.getSharedPreferences("tkp-secrets-v1", Context.MODE_PRIVATE);
        if (op.equals("secret.remove")) return PALHost.result(prefs.edit().remove(id).commit() ? PALHost.SUCCESS : PALHost.UNAVAILABLE);
        Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
        if (op.equals("secret.set")) {
            cipher.init(Cipher.ENCRYPT_MODE, key()); cipher.updateAAD(aad); byte[] encrypted = cipher.doFinal(PALHost.unbase64(data)), iv = cipher.getIV();
            String value = PALHost.base64(iv) + ":" + PALHost.base64(encrypted);
            return PALHost.result(prefs.edit().putString(id,value).commit() ? PALHost.SUCCESS : PALHost.UNAVAILABLE);
        }
        String stored = prefs.getString(id, null); if (stored == null) return PALHost.result(PALHost.SUCCESS, "found", false);
        String[] parts = stored.split(":", 2); if (parts.length != 2) return PALHost.result(PALHost.UNAVAILABLE);
        cipher.init(Cipher.DECRYPT_MODE, key(), new GCMParameterSpec(128, android.util.Base64.decode(parts[0], android.util.Base64.DEFAULT))); cipher.updateAAD(aad);
        return PALHost.result(PALHost.SUCCESS, "found", true, "data", PALHost.base64(cipher.doFinal(android.util.Base64.decode(parts[1], android.util.Base64.DEFAULT))));
    }
    private static JSONObject notification(JSONObject data) throws JSONException {
        if (PALHost.permissionStatus(2) != 2) return PALHost.result(PALHost.UNAVAILABLE);
        NotificationManager manager = PALHost.context.getSystemService(NotificationManager.class);
        manager.createNotificationChannel(new NotificationChannel("tunki", "Application notifications", NotificationManager.IMPORTANCE_DEFAULT));
        String id = data.getString("identifier"); int number = notificationIds.computeIfAbsent(id, key -> nextNotification.getAndIncrement());
        int icon = PALHost.context.getApplicationInfo().icon; if (icon == 0) icon = android.R.drawable.ic_dialog_info;
        Notification.Builder builder = new Notification.Builder(PALHost.context, "tunki").setSmallIcon(icon).setContentTitle(data.optString("title")).setContentText(data.optString("body")).setAutoCancel(true);
        builder.setContentIntent(notificationIntent(id, "", number * 32));
        Intent deletion = new Intent(PALHost.context, PALNotificationReceiver.class).putExtra("identifier", id);
        builder.setDeleteIntent(PendingIntent.getBroadcast(PALHost.context, number, deletion, PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE));
        JSONArray actions = PALHost.array(data, "actions");
        for (int i=0;i+1<actions.length() && i<30;i+=2) builder.addAction(new Notification.Action.Builder(null,actions.getString(i+1),notificationIntent(id,actions.getString(i),number * 32 + i + 1)).build());
        if (data.optDouble("timeout") > 0) builder.setTimeoutAfter((long)(data.optDouble("timeout") * 1000));
        manager.notify(number, builder.build()); return PALHost.result(PALHost.SUCCESS);
    }
    private static PendingIntent notificationIntent(String id, String action, int request) {
        Intent intent = new Intent(PALHost.context, PALActivity.class).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP).putExtra("tkp.notification",id).putExtra("tkp.action",action);
        return PendingIntent.getActivity(PALHost.context, request, intent, PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
    }
    static void receiveIntent(Intent intent) { if (intent.hasExtra("tkp.notification")) PALHost.emit("desktop.notification", "identifier", intent.getStringExtra("tkp.notification"), "action", intent.getStringExtra("tkp.action")); }
    private static JSONObject nowPlaying(JSONObject data) {
        if (media == null) {
            media = new MediaSession(PALHost.context,"TunkiPlatform");
            media.setCallback(new MediaSession.Callback() {
                @Override public void onPlay() { PALHost.emit("desktop.mediaKey", "key", 0); }
                @Override public void onPause() { PALHost.emit("desktop.mediaKey", "key", 0); }
                @Override public void onSkipToNext() { PALHost.emit("desktop.mediaKey", "key", 1); }
                @Override public void onSkipToPrevious() { PALHost.emit("desktop.mediaKey", "key", 2); }
                @Override public void onStop() { PALHost.emit("desktop.mediaKey", "key", 3); }
            }, PALHost.main);
        }
        media.setMetadata(new MediaMetadata.Builder().putString(MediaMetadata.METADATA_KEY_TITLE,data.optString("title")).putString(MediaMetadata.METADATA_KEY_ARTIST,data.optString("artist")).putLong(MediaMetadata.METADATA_KEY_DURATION,(long)(data.optDouble("duration")*1000)).build());
        boolean playing = data.optBoolean("playing"); media.setPlaybackState(new PlaybackState.Builder().setActions(PlaybackState.ACTION_PLAY_PAUSE | PlaybackState.ACTION_PLAY | PlaybackState.ACTION_PAUSE | PlaybackState.ACTION_SKIP_TO_NEXT | PlaybackState.ACTION_SKIP_TO_PREVIOUS | PlaybackState.ACTION_STOP).setState(playing ? PlaybackState.STATE_PLAYING : PlaybackState.STATE_PAUSED,(long)(data.optDouble("position")*1000),playing ? 1 : 0).build()); media.setActive(true); return PALHost.result(PALHost.SUCCESS);
    }
    private static JSONObject locationStart(JSONObject data) {
        if (PALHost.permissionStatus(0) != 2) return PALHost.result(PALHost.UNAVAILABLE);
        stopLocation(); LocationManager manager = PALHost.context.getSystemService(LocationManager.class);
        String provider = PALHost.granted(Manifest.permission.ACCESS_FINE_LOCATION) && manager.isProviderEnabled(LocationManager.GPS_PROVIDER) ? LocationManager.GPS_PROVIDER : LocationManager.NETWORK_PROVIDER;
        if (!manager.isProviderEnabled(provider)) return PALHost.result(PALHost.UNAVAILABLE);
        locationListener = location -> PALHost.emit("location.fix", "latitude", location.getLatitude(), "longitude", location.getLongitude(), "altitude", location.hasAltitude() ? location.getAltitude() : -1, "accuracy", location.hasAccuracy() ? location.getAccuracy() : -1, "speed", location.hasSpeed() ? location.getSpeed() : -1, "course", location.hasBearing() ? location.getBearing() : -1, "timestamp", location.getTime()/1000.0);
        manager.requestLocationUpdates(provider, 1000, 0, locationListener, Looper.getMainLooper()); return PALHost.result(PALHost.SUCCESS);
    }
    private static void stopLocation() { if (locationListener != null) { PALHost.context.getSystemService(LocationManager.class).removeUpdates(locationListener); locationListener = null; } }
    private static Sensor sensor(int kind) { int[] types = { Sensor.TYPE_ACCELEROMETER, Sensor.TYPE_GYROSCOPE, Sensor.TYPE_MAGNETIC_FIELD, Sensor.TYPE_PRESSURE, Sensor.TYPE_LIGHT }; return kind >= 0 && kind < types.length ? PALHost.context.getSystemService(SensorManager.class).getDefaultSensor(types[kind]) : null; }
    private static JSONObject sensorStart(JSONObject data) throws JSONException {
        int kind = data.getInt("kind"); Sensor sensor = sensor(kind); if (sensor == null) return PALHost.result(PALHost.UNSUPPORTED);
        stopSensor(kind); int interval = (int)Math.min(Integer.MAX_VALUE, Math.max(1000,data.optDouble("interval",0.1)*1000000));
        SensorEventListener listener = new SensorEventListener() {
            @Override public void onAccuracyChanged(Sensor sensor, int accuracy) {}
            @Override public void onSensorChanged(SensorEvent event) { PALHost.emit("sensor.reading", "kind", kind, "timestamp", event.timestamp/1e9, "x", event.values[0], "y", event.values.length > 1 ? event.values[1] : 0, "z", event.values.length > 2 ? event.values[2] : 0); }
        };
        if (!PALHost.context.getSystemService(SensorManager.class).registerListener(listener,sensor,interval,PALHost.main)) return PALHost.result(PALHost.UNAVAILABLE);
        sensorListeners.put(kind,listener); return PALHost.result(PALHost.SUCCESS);
    }
    private static void stopSensor(int kind) { SensorEventListener listener = sensorListeners.remove(kind); if (listener != null) PALHost.context.getSystemService(SensorManager.class).unregisterListener(listener); }
    private static synchronized JSONObject nsd(String op, JSONObject data) throws JSONException {
        NsdManager manager = PALHost.context.getSystemService(NsdManager.class);
        if (op.equals("nsd.stop")) {
            if (registration != null) { try { manager.unregisterService(registration); } catch (IllegalArgumentException ignored) {} registration = null; }
            lastService = null; return PALHost.result(PALHost.SUCCESS);
        }
        if (op.equals("nsd.update")) {
            if (lastService == null) return PALHost.result(PALHost.INVALID);
            data = PALHost.object("name",lastService.getString("name"),"type",lastService.getString("type"),"port",lastService.getInt("port"),"records",PALHost.array(data,"records"));
        }
        NsdServiceInfo info = new NsdServiceInfo(); info.setServiceName(data.getString("name")); info.setServiceType(data.getString("type")); info.setPort(data.getInt("port"));
        JSONArray records = PALHost.array(data,"records");
        for (int i=0;i<records.length();i++) {
            JSONObject record = records.getJSONObject(i);
            String key = record.getString("key");
            if (!record.has("data")) { info.setAttribute(key, (String)null); continue; }
            byte[] value = PALHost.unbase64(record);
            if (Build.VERSION.SDK_INT >= 37) {
                try {
                    NsdServiceInfo.class.getMethod("setAttribute", String.class, byte[].class).invoke(info, key, value);
                    continue;
                } catch (ReflectiveOperationException ignored) { }
            }
            // Older public NSD APIs accept text attributes only. Preserve the
            // exact bytes for UTF-8 and report unsupported for binary values.
            try { info.setAttribute(key, StandardCharsets.UTF_8.newDecoder().decode(ByteBuffer.wrap(value)).toString()); }
            catch (CharacterCodingException invalid) { return PALHost.result(PALHost.UNSUPPORTED); }
        }
        if (registration != null) { try { manager.unregisterService(registration); } catch (IllegalArgumentException ignored) {} registration = null; }
        lastService = data;
        registration = new NsdManager.RegistrationListener() {
            @Override public void onRegistrationFailed(NsdServiceInfo info,int code) { if (registration == this) registration = null; }
            @Override public void onServiceRegistered(NsdServiceInfo info) {}
            @Override public void onUnregistrationFailed(NsdServiceInfo info,int code) {}
            @Override public void onServiceUnregistered(NsdServiceInfo info) {}
        };
        manager.registerService(info,NsdManager.PROTOCOL_DNS_SD,registration); return PALHost.result(PALHost.SUCCESS);
    }
    static void shutdown() { stopLocation(); for (Integer kind : sensorListeners.keySet()) stopSensor(kind); if (media != null) { media.release(); media = null; } inhibits.clear(); updateInhibition(); dialogs.clear(); try { nsd("nsd.stop",new JSONObject()); } catch (Exception ignored) {} AndroidMIDI.shutdown(); AndroidAccessibility.stop(); }
}
