package org.tunki.platform;

import android.content.Context;
import android.graphics.Rect;
import android.os.Bundle;
import android.view.View;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityManager;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityNodeProvider;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.Map;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * Each logical PAL window owns a virtual accessibility tree, which can be
 * reattached to its replacement Activity's View without changing node IDs.
 */
final class AndroidAccessibility {
  private static final Map<Long, Tree> trees = new HashMap<>();
  private static AccessibilityManager manager;
  private static final AccessibilityManager.AccessibilityStateChangeListener listener =
      enabled -> PALHost.emit("accessibility.active", "value", enabled);
  private static final String[] roles = {"android.view.ViewGroup", "android.view.ViewGroup",
      "android.widget.Button", "android.widget.TextView", "android.widget.EditText",
      "android.widget.CheckBox", "android.widget.SeekBar", "android.widget.ListView",
      "android.view.View", "android.widget.ImageView", "android.widget.TextView",
      "android.widget.TableLayout"};

  private static final class Tree extends AccessibilityNodeProvider {
    final long window;
    View host;
    String focus = "0";
    final Map<String, Integer> ids = new HashMap<>();
    final Map<Integer, JSONObject> nodes = new LinkedHashMap<>();
    int next = 1;
    Tree(long window) {
      this.window = window;
    }

    void attach(View view) {
      if (host != null)
        host.setAccessibilityDelegate(null);
      host = view;
      if (view == null)
        return;
      view.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_YES);
      view.setAccessibilityDelegate(new View.AccessibilityDelegate() {
        @Override
        public AccessibilityNodeProvider getAccessibilityNodeProvider(View ignored) {
          return Tree.this;
        }
      });
      view.sendAccessibilityEvent(AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED);
    }
    @Override
    public AccessibilityNodeInfo createAccessibilityNodeInfo(int id) {
      if (host == null)
        return null;
      if (id == View.NO_ID) {
        AccessibilityNodeInfo info = AccessibilityNodeInfo.obtain(host);
        host.onInitializeAccessibilityNodeInfo(info);
        for (Map.Entry<Integer, JSONObject> item : nodes.entrySet())
          if (item.getValue().optString("parent").equals("0"))
            info.addChild(host, item.getKey());
        return info;
      }
      JSONObject node = nodes.get(id);
      if (node == null)
        return null;
      AccessibilityNodeInfo info = AccessibilityNodeInfo.obtain(host, id);
      info.setPackageName(host.getContext().getPackageName());
      int role = node.optInt("role");
      info.setClassName(role >= 0 && role < roles.length ? roles[role] : "android.view.View");
      Integer parent = ids.get(node.optString("parent"));
      if (parent != null)
        info.setParent(host, parent);
      else
        info.setParent(host);
      for (Map.Entry<Integer, JSONObject> item : nodes.entrySet())
        if (item.getValue().optString("parent").equals(node.optString("id")))
          info.addChild(host, item.getKey());
      info.setText(node.optString("value"));
      info.setContentDescription(node.optString("label"));
      info.setHintText(node.optString("hint"));
      int state = node.optInt("state");
      info.setEnabled((state & 1) != 0);
      info.setFocused((state & 2) != 0);
      info.setSelected((state & 4) != 0);
      info.setCheckable(role == 5);
      info.setChecked((state & 8) != 0);
      info.setFocusable(true);
      info.setVisibleToUser(host.isShown());
      info.setAccessibilityFocused(focus.equals(node.optString("id")));
      info.setClickable(role == 2 || role == 5 || role == 10);
      if (info.isClickable())
        info.addAction(AccessibilityNodeInfo.ACTION_CLICK);
      info.addAction(AccessibilityNodeInfo.ACTION_ACCESSIBILITY_FOCUS);
      info.addAction(AccessibilityNodeInfo.ACTION_CLEAR_ACCESSIBILITY_FOCUS);
      info.addAction(AccessibilityNodeInfo.ACTION_FOCUS);
      info.addAction(AccessibilityNodeInfo.AccessibilityAction.ACTION_SHOW_ON_SCREEN);
      if (role == 6) {
        info.addAction(AccessibilityNodeInfo.ACTION_SCROLL_FORWARD);
        info.addAction(AccessibilityNodeInfo.ACTION_SCROLL_BACKWARD);
      }
      float scale = host.getResources().getDisplayMetrics().density;
      int x = Math.round((float) node.optDouble("x") * scale),
          y = Math.round((float) node.optDouble("y") * scale);
      Rect bounds = new Rect(x, y, x + Math.round((float) node.optDouble("width") * scale),
          y + Math.round((float) node.optDouble("height") * scale));
      info.setBoundsInParent(bounds);
      int[] location = new int[2];
      host.getLocationOnScreen(location);
      bounds.offset(location[0], location[1]);
      info.setBoundsInScreen(bounds);
      return info;
    }
    @Override
    public boolean performAction(int id, int action, Bundle args) {
      JSONObject node = nodes.get(id);
      if (node == null)
        return false;
      int value;
      switch (action) {
        case AccessibilityNodeInfo.ACTION_CLICK:
          value = 0;
          break;
        case AccessibilityNodeInfo.ACTION_ACCESSIBILITY_FOCUS:
          focus = node.optString("id");
          send(id, AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUSED);
          value = 1;
          break;
        case AccessibilityNodeInfo.ACTION_CLEAR_ACCESSIBILITY_FOCUS:
          focus = "0";
          send(id, AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUS_CLEARED);
          return true;
        case AccessibilityNodeInfo.ACTION_FOCUS:
          value = 1;
          break;
        case AccessibilityNodeInfo.ACTION_SCROLL_FORWARD:
          value = 2;
          break;
        case AccessibilityNodeInfo.ACTION_SCROLL_BACKWARD:
          value = 3;
          break;
        default:
          if (action == AccessibilityNodeInfo.AccessibilityAction.ACTION_SHOW_ON_SCREEN.getId())
            value = 4;
          else
            return false;
      }
      PALHost.emit("accessibility.action", "window", Long.toUnsignedString(window), "id",
          node.optString("id"), "action", value);
      return true;
    }
    @Override
    public AccessibilityNodeInfo findFocus(int kind) {
      Integer id = ids.get(focus);
      return id == null ? null : createAccessibilityNodeInfo(id);
    }
    void send(int id, int type) {
      if (host == null || manager == null || !manager.isEnabled() || host.getParent() == null)
        return;
      AccessibilityEvent event = AccessibilityEvent.obtain(type);
      event.setPackageName(host.getContext().getPackageName());
      event.setClassName("android.view.View");
      event.setSource(host, id);
      host.getParent().requestSendAccessibilityEvent(host, event);
    }
    void setTree(JSONArray values) {
      nodes.clear();
      for (int i = 0; i < values.length(); i++) {
        JSONObject node = values.optJSONObject(i);
        if (node == null)
          continue;
        int id = ids.computeIfAbsent(node.optString("id"), key -> next++);
        nodes.put(id, node);
      }
      ids.entrySet().removeIf(item -> !nodes.containsKey(item.getValue()));
      if (host != null)
        host.sendAccessibilityEvent(AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED);
    }
  }

  static void attachWindow(long id, View view) {
    Tree tree = trees.get(id);
    if (tree != null)
      tree.attach(view);
  }
  static void removeWindow(long id) {
    Tree tree = trees.remove(id);
    if (tree != null)
      tree.attach(null);
  }
  private static void start() {
    if (manager != null)
      return;
    Context context = PALHost.applicationContext();
    if (context != null) {
      manager = context.getSystemService(AccessibilityManager.class);
      if (manager != null)
        manager.addAccessibilityStateChangeListener(listener);
    }
  }
  static JSONObject command(String op, JSONObject data) throws JSONException {
    switch (op) {
      case "accessibility.start":
        PALHost.main.post(AndroidAccessibility::start);
        return PALHost.result(PALHost.SUCCESS);
      case "accessibility.active":
        return PALHost.result(PALHost.SUCCESS, "value",
            PALHost.context.getSystemService(AccessibilityManager.class).isEnabled());
      case "accessibility.tree": {
        long id = Long.parseUnsignedLong(data.getString("window"));
        if (id == 0)
          return PALHost.result(PALHost.INVALID);
        JSONArray values = data.getJSONArray("nodes");
        PALHost.main.post(() -> {
          start();
          Tree tree = trees.computeIfAbsent(id, Tree::new);
          View view = NativeWindows.view(id);
          if (tree.host != view)
            tree.attach(view);
          tree.setTree(values);
        });
        return PALHost.result(PALHost.SUCCESS);
      }
      case "accessibility.focus": {
        long id = Long.parseUnsignedLong(data.getString("window"));
        PALHost.main.post(() -> {
          Tree tree = trees.get(id);
          if (tree != null) {
            tree.focus = data.optString("id");
            Integer node = tree.ids.get(tree.focus);
            if (node != null)
              tree.send(node, AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUSED);
          }
        });
        return PALHost.result(PALHost.SUCCESS);
      }
      case "accessibility.announce":
        PALHost.main.post(() -> {
          if (PALHost.activity != null)
            PALHost.activity.findViewById(android.R.id.content)
                .announceForAccessibility(data.optString("text"));
        });
        return PALHost.result(PALHost.SUCCESS);
      case "accessibility.stop":
        stop();
        return PALHost.result(PALHost.SUCCESS);
      default:
        return PALHost.result(PALHost.UNSUPPORTED);
    }
  }
  static void stop() {
    PALHost.main.post(() -> {
      if (manager != null)
        manager.removeAccessibilityStateChangeListener(listener);
      for (Tree tree : trees.values()) tree.attach(null);
      trees.clear();
      manager = null;
    });
  }
}
