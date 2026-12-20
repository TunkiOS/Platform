package org.tunki.platform;

import android.Manifest;
import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkRequest;
import android.net.wifi.ScanResult;
import android.net.wifi.WifiInfo;
import android.net.wifi.WifiManager;
import android.net.wifi.WifiNetworkSpecifier;
import android.net.wifi.WifiNetworkSuggestion;
import android.os.Build;
import android.os.ParcelFileDescriptor;
import android.provider.Settings;
import org.json.JSONArray;
import org.json.JSONObject;
import org.json.JSONException;
import java.util.ArrayList;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;

final class AndroidWiFi {
    private static final int JOIN_CODE = 0x544a;
    private static final String INTERFACE = "wlan0";
    private static boolean registered;
    private static final Map<String, Boolean> scans = new ConcurrentHashMap<>();
    private static final Map<String, ConnectivityManager.NetworkCallback> requests = new ConcurrentHashMap<>();
    private static final Map<String, Network> networks = new ConcurrentHashMap<>();
    private static volatile String systemRequest, systemSSID;
    private static final BroadcastReceiver receiver = new BroadcastReceiver() {
        @Override public void onReceive(Context context, Intent intent) {
            String action = intent.getAction();
            if (WifiManager.SCAN_RESULTS_AVAILABLE_ACTION.equals(action)) {
                boolean fresh = intent.getBooleanExtra(WifiManager.EXTRA_RESULTS_UPDATED, false);
                for (String request : scans.keySet()) finishScan(request, fresh);
            } else {
                PALHost.emit("wifi.link", "interface", INTERFACE);
                checkSystemJoin();
            }
        }
    };
    static void initialize() {
        if (registered) return;
        IntentFilter filter = new IntentFilter(WifiManager.SCAN_RESULTS_AVAILABLE_ACTION);
        filter.addAction(WifiManager.NETWORK_STATE_CHANGED_ACTION);
        filter.addAction(WifiManager.WIFI_STATE_CHANGED_ACTION);
        if (Build.VERSION.SDK_INT >= 33) PALHost.context.registerReceiver(receiver, filter, Context.RECEIVER_NOT_EXPORTED);
        else PALHost.context.registerReceiver(receiver, filter);
        registered = true;
    }
    static void shutdown() {
        if (registered) { PALHost.context.unregisterReceiver(receiver); registered = false; }
        for (String request : requests.keySet()) release(request);
        scans.clear(); systemRequest = null; systemSSID = null;
    }
    private static boolean permitted() { return PALHost.granted(Manifest.permission.ACCESS_FINE_LOCATION); }
    private static int band(int frequency) { return frequency >= 5925 ? 3 : frequency >= 4900 ? 2 : frequency >= 2400 ? 1 : 0; }
    private static int channel(int frequency) {
        if (frequency == 2484) return 14;
        if (frequency >= 2412 && frequency <= 2472) return (frequency - 2407) / 5;
        if (frequency == 5935) return 2;
        if (frequency >= 5955 && frequency <= 7115) return (frequency - 5950) / 5;
        if (frequency >= 5000 && frequency <= 5895) return (frequency - 5000) / 5;
        return 0;
    }
    private static int security(String capabilities) {
        if (capabilities.contains("EAP")) return 5;
        if (capabilities.contains("SAE")) return 4;
        if (capabilities.contains("WPA2") || capabilities.contains("RSN")) return 3;
        if (capabilities.contains("WPA")) return 2;
        return capabilities.contains("WEP") ? 1 : 0;
    }
    private static JSONObject network(String ssid, String bssid, int rssi, int frequency, int security) {
        return PALHost.object("ssid", ssid, "bssid", bssid, "rssi", rssi, "channel", channel(frequency), "band", band(frequency), "security", security);
    }
    private static String normalizedSSID(String ssid) {
        if (ssid == null || ssid.equals("<unknown ssid>")) return "";
        return ssid.startsWith("\"") && ssid.endsWith("\"") && ssid.length() >= 2 ? ssid.substring(1, ssid.length() - 1) : ssid;
    }
    private static JSONArray results() {
        JSONArray values = new JSONArray();
        for (ScanResult result : PALHost.wifiManager().getScanResults())
            values.put(network(result.SSID, result.BSSID, result.level, result.frequency, security(result.capabilities)));
        return values;
    }
    private static void finishScan(String request, boolean fresh) {
        if (scans.remove(request) == null) return;
        try { PALHost.emit("wifi.scan", "request", request, "interface", INTERFACE, "status", fresh ? PALHost.SUCCESS : PALHost.UNAVAILABLE, "networks", permitted() ? results() : new JSONArray()); }
        catch (SecurityException failure) { PALHost.emit("wifi.scan", "request", request, "interface", INTERFACE, "status", PALHost.UNAVAILABLE, "networks", new JSONArray()); }
    }
    static JSONObject command(String operation, JSONObject data) throws JSONException {
        WifiManager wifi = PALHost.wifiManager(); if (wifi == null) return PALHost.result(PALHost.UNSUPPORTED);
        switch (operation) {
            case "wifi.names": return PALHost.result(PALHost.SUCCESS, "names", new JSONArray().put(INTERFACE));
            case "wifi.address": return PALHost.result(PALHost.UNSUPPORTED); // Android redacts the hardware MAC for ordinary apps.
            case "wifi.current":
                if (!permitted() || !wifi.isWifiEnabled()) return PALHost.result(PALHost.UNAVAILABLE);
                WifiInfo info = wifi.getConnectionInfo();
                if (info == null || info.getNetworkId() == -1) return PALHost.result(PALHost.UNAVAILABLE);
                String ssid = normalizedSSID(info.getSSID()); if (ssid.isEmpty()) return PALHost.result(PALHost.UNAVAILABLE);
                int wifiSecurity;
                switch (info.getCurrentSecurityType()) {
                    case WifiInfo.SECURITY_TYPE_WEP: wifiSecurity = 1; break;
                    case WifiInfo.SECURITY_TYPE_PSK: wifiSecurity = 3; break;
                    case WifiInfo.SECURITY_TYPE_SAE: wifiSecurity = 4; break;
                    case WifiInfo.SECURITY_TYPE_EAP: wifiSecurity = 5; break;
                    default: wifiSecurity = 0; break;
                }
                return PALHost.result(PALHost.SUCCESS, "network", network(ssid, info.getBSSID(), info.getRssi(), info.getFrequency(), wifiSecurity));
            case "wifi.scan":
                if (!permitted()) return PALHost.result(PALHost.UNAVAILABLE);
                String scan = data.getString("request");
                if (scans.putIfAbsent(scan, true) != null) return PALHost.result(PALHost.INVALID);
                if (!wifi.startScan()) { finishScan(scan, false); return PALHost.result(PALHost.SUCCESS); }
                PALHost.main.postDelayed(() -> finishScan(scan, false), 10000); return PALHost.result(PALHost.SUCCESS);
            case "wifi.join": return join(data);
            case "wifi.bind":
                Network network = networks.get(data.getString("request")); if (network == null) return PALHost.result(PALHost.UNAVAILABLE);
                try (ParcelFileDescriptor fd = ParcelFileDescriptor.fromFd(data.getInt("descriptor"))) { network.bindSocket(fd.getFileDescriptor()); return PALHost.result(PALHost.SUCCESS); }
                catch (java.io.IOException failure) { return PALHost.result(PALHost.UNAVAILABLE); }
            case "wifi.release": release(data.getString("request")); return PALHost.result(PALHost.SUCCESS);
            case "wifi.leave": for (String request : requests.keySet()) release(request); return PALHost.result(PALHost.SUCCESS);
            default: return PALHost.result(PALHost.UNSUPPORTED);
        }
    }
    private static void joinEvent(String request, int status) { PALHost.emit("wifi.join", "request", request, "interface", INTERFACE, "status", status); }
    private static boolean useWpa3(String ssid) {
        WifiManager wifi = PALHost.wifiManager();
        if (!wifi.isWpa3SaeSupported() || !permitted()) return false;
        for (ScanResult result : wifi.getScanResults()) {
            if (ssid.equals(result.SSID) && result.capabilities.contains("SAE")) return true;
        }
        return false;
    }
    private static JSONObject join(JSONObject data) throws JSONException {
        if (!permitted() || (Build.VERSION.SDK_INT >= 33 && !PALHost.granted("android.permission.NEARBY_WIFI_DEVICES"))) return PALHost.result(PALHost.UNAVAILABLE);
        String request = data.getString("request"), ssid = data.getString("ssid"), passphrase = data.optString("passphrase");
        boolean wpa3 = !passphrase.isEmpty() && useWpa3(ssid);
        if (data.optInt("mode") == 1) {
            WifiNetworkSpecifier.Builder spec = new WifiNetworkSpecifier.Builder().setSsid(ssid);
            if (wpa3) spec.setWpa3Passphrase(passphrase);
            else if (!passphrase.isEmpty()) spec.setWpa2Passphrase(passphrase);
            NetworkRequest networkRequest = new NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
                .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET).setNetworkSpecifier(spec.build()).build();
            ConnectivityManager manager = PALHost.context.getSystemService(ConnectivityManager.class);
            ConnectivityManager.NetworkCallback callback = new ConnectivityManager.NetworkCallback() {
                @Override public void onAvailable(Network network) {
                    if (requests.get(request) == this && networks.put(request, network) == null) { joinEvent(request, PALHost.SUCCESS); PALHost.emit("wifi.link", "interface", INTERFACE); }
                }
                @Override public void onUnavailable() { if (requests.remove(request, this)) joinEvent(request, PALHost.UNAVAILABLE); }
                @Override public void onLost(Network network) { if (networks.remove(request, network)) { release(request); PALHost.emit("wifi.link", "interface", INTERFACE); } }
            };
            if (requests.putIfAbsent(request, callback) != null) return PALHost.result(PALHost.INVALID);
            try { manager.requestNetwork(networkRequest, callback, 30000); }
            catch (RuntimeException failure) { requests.remove(request); return PALHost.result(PALHost.UNAVAILABLE); }
            return PALHost.result(PALHost.SUCCESS);
        }
        if (data.optInt("mode") != 0) return PALHost.result(PALHost.INVALID);
        Activity activity = PALHost.activity; if (activity == null || systemRequest != null) return PALHost.result(PALHost.UNAVAILABLE);
        WifiNetworkSuggestion.Builder builder = new WifiNetworkSuggestion.Builder().setSsid(ssid);
        if (wpa3) builder.setWpa3Passphrase(passphrase);
        else if (!passphrase.isEmpty()) builder.setWpa2Passphrase(passphrase);
        ArrayList<WifiNetworkSuggestion> list = new ArrayList<>(); list.add(builder.build());
        Intent intent = new Intent(Settings.ACTION_WIFI_ADD_NETWORKS).putParcelableArrayListExtra(Settings.EXTRA_WIFI_NETWORK_LIST, list);
        systemRequest = request; systemSSID = ssid;
        activity.runOnUiThread(() -> { try { activity.startActivityForResult(intent, JOIN_CODE); } catch (RuntimeException error) { finishSystem(PALHost.UNAVAILABLE); } });
        PALHost.main.postDelayed(() -> { if (request.equals(systemRequest)) finishSystem(PALHost.UNAVAILABLE); }, 120000);
        return PALHost.result(PALHost.SUCCESS);
    }
    static boolean activityResult(int code, int result, Intent data) {
        if (code != JOIN_CODE) return false;
        if (result != Activity.RESULT_OK) finishSystem(PALHost.UNAVAILABLE); else checkSystemJoin();
        return true;
    }
    private static synchronized void checkSystemJoin() {
        if (systemRequest == null || !permitted()) return;
        WifiInfo info = PALHost.wifiManager().getConnectionInfo();
        if (info != null && systemSSID.equals(normalizedSSID(info.getSSID()))) finishSystem(PALHost.SUCCESS);
    }
    private static synchronized void finishSystem(int status) {
        String request = systemRequest; systemRequest = null; systemSSID = null;
        if (request != null) joinEvent(request, status);
    }
    private static void release(String request) {
        ConnectivityManager.NetworkCallback callback = requests.remove(request); networks.remove(request);
        if (callback != null) try { PALHost.context.getSystemService(ConnectivityManager.class).unregisterNetworkCallback(callback); } catch (IllegalArgumentException ignored) {}
        if (request.equals(systemRequest)) finishSystem(PALHost.UNAVAILABLE);
    }
}
