package org.tunki.platform;

import android.app.Activity;
import android.graphics.Rect;
import android.os.Bundle;
import android.view.View;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityManager;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityNodeProvider;
import org.json.JSONArray;
import org.json.JSONObject;
import org.json.JSONException;

import java.util.*;

final class AndroidAccessibility {
    private static View host;
    private static String window = "0", focus = "0";
    private static final Map<String,Integer> ids = new HashMap<>();
    private static final Map<Integer, JSONObject> nodes = new LinkedHashMap<>();
    private static int next = 1;
    private static AccessibilityManager manager;
    private static final AccessibilityManager.AccessibilityStateChangeListener listener = enabled -> PALHost.emit("accessibility.active", "value", enabled);
    private static final String[] roles = {"android.view.ViewGroup", "android.view.ViewGroup", "android.widget.Button", "android.widget.TextView", "android.widget.EditText", "android.widget.CheckBox", "android.widget.SeekBar", "android.widget.ListView", "android.view.View", "android.widget.ImageView", "android.widget.TextView", "android.widget.TableLayout"};
    private static final AccessibilityNodeProvider provider = new AccessibilityNodeProvider() {
        @Override public AccessibilityNodeInfo createAccessibilityNodeInfo(int id) {
            if (host == null) return null;
            if (id == View.NO_ID) {
                AccessibilityNodeInfo info = AccessibilityNodeInfo.obtain(host);
                host.onInitializeAccessibilityNodeInfo(info);
                for (Map.Entry<Integer,JSONObject> item : nodes.entrySet()) if (item.getValue().optString("parent").equals("0")) info.addChild(host,item.getKey());
                return info;
            }
            JSONObject node = nodes.get(id); if (node == null) return null;
            AccessibilityNodeInfo info = AccessibilityNodeInfo.obtain(host,id);
            info.setPackageName(host.getContext().getPackageName());
            int role = node.optInt("role"); info.setClassName(role >= 0 && role < roles.length ? roles[role] : "android.view.View");
            Integer parent = ids.get(node.optString("parent")); if (parent != null) info.setParent(host,parent); else info.setParent(host);
            for (Map.Entry<Integer,JSONObject> item : nodes.entrySet()) if (item.getValue().optString("parent").equals(node.optString("id"))) info.addChild(host,item.getKey());
            info.setText(node.optString("value")); info.setContentDescription(node.optString("label")); info.setHintText(node.optString("hint"));
            int state = node.optInt("state"); info.setEnabled((state & 1) != 0); info.setFocused((state & 2) != 0); info.setSelected((state & 4) != 0);
            info.setCheckable(role == 5); info.setChecked((state & 8) != 0); info.setFocusable(true); info.setVisibleToUser(host.isShown());
            info.setAccessibilityFocused(focus.equals(node.optString("id"))); info.setClickable(role == 2 || role == 5 || role == 10);
            if (info.isClickable()) info.addAction(AccessibilityNodeInfo.ACTION_CLICK);
            info.addAction(AccessibilityNodeInfo.ACTION_ACCESSIBILITY_FOCUS); info.addAction(AccessibilityNodeInfo.ACTION_CLEAR_ACCESSIBILITY_FOCUS);
            info.addAction(AccessibilityNodeInfo.ACTION_FOCUS); info.addAction(AccessibilityNodeInfo.AccessibilityAction.ACTION_SHOW_ON_SCREEN);
            if (role == 6) { info.addAction(AccessibilityNodeInfo.ACTION_SCROLL_FORWARD); info.addAction(AccessibilityNodeInfo.ACTION_SCROLL_BACKWARD); }
            float scale = host.getResources().getDisplayMetrics().density;
            int x = Math.round((float)node.optDouble("x") * scale), y = Math.round((float)node.optDouble("y") * scale);
            Rect bounds = new Rect(x,y,x+Math.round((float)node.optDouble("width") * scale),y+Math.round((float)node.optDouble("height") * scale));
            info.setBoundsInParent(bounds); int[] location = new int[2]; host.getLocationOnScreen(location); bounds.offset(location[0],location[1]); info.setBoundsInScreen(bounds);
            return info;
        }
        @Override public boolean performAction(int id, int action, Bundle args) {
            JSONObject node = nodes.get(id); if (node == null) return false;
            int value;
            switch(action) {
                case AccessibilityNodeInfo.ACTION_CLICK: value = 0; break;
                case AccessibilityNodeInfo.ACTION_ACCESSIBILITY_FOCUS: focus = node.optString("id"); send(id,AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUSED); value = 1; break;
                case AccessibilityNodeInfo.ACTION_CLEAR_ACCESSIBILITY_FOCUS: focus = "0"; send(id,AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUS_CLEARED); return true;
                case AccessibilityNodeInfo.ACTION_FOCUS: value = 1; break;
                case AccessibilityNodeInfo.ACTION_SCROLL_FORWARD: value = 2; break;
                case AccessibilityNodeInfo.ACTION_SCROLL_BACKWARD: value = 3; break;
                default: if (action == AccessibilityNodeInfo.AccessibilityAction.ACTION_SHOW_ON_SCREEN.getId()) value=4; else return false;
            }
            PALHost.emit("accessibility.action", "window",window,"id",node.optString("id"),"action",value); return true;
        }
        @Override public AccessibilityNodeInfo findFocus(int kind) { Integer id = ids.get(focus); return id == null ? null : createAccessibilityNodeInfo(id); }
    };
    private static void send(int id, int type) {
        if (host == null || manager == null || !manager.isEnabled() || host.getParent() == null) return;
        AccessibilityEvent event = AccessibilityEvent.obtain(type); event.setPackageName(host.getContext().getPackageName()); event.setClassName("android.view.View"); event.setSource(host,id);
        host.getParent().requestSendAccessibilityEvent(host,event);
    }
    private static void attach() {
        Activity activity = PALHost.activity; if (activity == null) return;
        manager = activity.getSystemService(AccessibilityManager.class); manager.addAccessibilityStateChangeListener(listener);
        host = activity.findViewById(android.R.id.content);
        host.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_YES);
        host.setAccessibilityDelegate(new View.AccessibilityDelegate() { @Override public AccessibilityNodeProvider getAccessibilityNodeProvider(View view) { return provider; } });
    }
    static JSONObject command(String op, JSONObject data) throws JSONException {
        switch(op) {
            case "accessibility.start": PALHost.main.post(AndroidAccessibility::attach); return PALHost.result(PALHost.SUCCESS);
            case "accessibility.active": return PALHost.result(PALHost.SUCCESS,"value",PALHost.context.getSystemService(AccessibilityManager.class).isEnabled());
            case "accessibility.tree": {
                String newWindow = data.getString("window"); JSONArray values = data.getJSONArray("nodes");
                PALHost.main.post(() -> { if (host == null) attach(); if (!newWindow.equals(window)) { ids.clear(); next=1; focus="0"; } window=newWindow; nodes.clear();
                    for(int i=0;i<values.length();i++) { JSONObject node=values.optJSONObject(i); if(node==null) continue; int id=ids.computeIfAbsent(node.optString("id"),key->next++); nodes.put(id,node); }
                    if(host!=null) host.sendAccessibilityEvent(AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED);
                }); return PALHost.result(PALHost.SUCCESS);
            }
            case "accessibility.focus": PALHost.main.post(() -> { focus=data.optString("id"); Integer id=ids.get(focus); if(id!=null) send(id,AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUSED); }); return PALHost.result(PALHost.SUCCESS);
            case "accessibility.announce": PALHost.main.post(() -> { if(host!=null) host.announceForAccessibility(data.optString("text")); }); return PALHost.result(PALHost.SUCCESS);
            case "accessibility.stop": stop(); return PALHost.result(PALHost.SUCCESS);
            default: return PALHost.result(PALHost.UNSUPPORTED);
        }
    }
    static void stop() { PALHost.main.post(() -> { if(manager!=null) manager.removeAccessibilityStateChangeListener(listener); if(host!=null) host.setAccessibilityDelegate(null); host=null; manager=null; nodes.clear(); ids.clear(); window="0"; focus="0"; }); }
}
