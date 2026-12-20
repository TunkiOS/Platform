package org.tunki.platform;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.ActivityOptions;
import android.app.Presentation;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Rect;
import android.hardware.display.DisplayManager;
import android.os.Bundle;
import android.view.Display;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.FrameLayout;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.Set;

/**
 * Process-owned windowing controller. All host changes run on the main
 * Looper; immutable display records and typed JNI callbacks cross to PAL.
 */
final class NativeWindows {
  private NativeWindows() {}
  static final int CREATE = 1, DESTROY = 2, ASSIGN = 3, FRAME = 4, VISIBLE = 5, TITLE = 6,
                   STATE = 7, ACTIVATE = 8, MODE = 9, IME_BEGIN = 10, IME_END = 11, IME_CARET = 12,
                   IME_PURPOSE = 13, IME_SURROUNDING = 14, POINTER_LOCK = 15, SCENE_DESTROY = 16,
                   INPUT_START = 17, INPUT_STOP = 18, SENSOR_START = 19, SENSOR_STOP = 20,
                   RUMBLE = 21, LIMITS = 22, CURSOR = 23, DROP_TYPES = 24;
  private static final String WINDOW_ID = "org.tunki.platform.window";
  private static native void nativeBind();
  private static native void nativeDisplaysChanged();
  static native void nativeHost(long id, long host);
  static native void nativeSurface(
      long id, long host, android.view.Surface surface, int width, int height);
  static native void nativeState(long id, long host, int display, double x, double y, double width,
      double height, double scale, boolean ready, boolean visible, boolean focused, int state);
  static native void nativeComplete(long id, long serial, int status);
  static native void nativeEvent(long id, long host, int event);
  static native void nativePointer(long id, long host, int kind, int phase, int pointer,
      int buttons, double x, double y, double pressure, int modifiers);
  static native void nativeScroll(long id, long host, double x, double y, double dx, double dy,
      boolean precise, int modifiers, boolean relative);
  static native void nativeKey(long id, long host, int usage, boolean down, boolean repeat,
      int modifiers, byte[] characters);
  static native void nativeText(
      long id, long host, byte[] text, int start, int length, boolean composing);
  static native void nativeDrag(long id, long host, int phase, double x, double y, byte[] text);
  static native void nativeApplication(int event, boolean value);
  static native void nativeGamepad(long generation, long id, byte[] name, boolean connected);
  static native void nativeGamepadState(long generation, long id, int buttons, double lx, double ly,
      double rx, double ry, double lt, double rt);
  static native void nativeSensor(
      long generation, int kind, double timestamp, double x, double y, double z);

  private static final Map<Long, Slot> slots = new LinkedHashMap<>();
  private static final Map<Long, Request> pending = new HashMap<>();
  private static final Map<Long, PresentationHost> presentations = new HashMap<>();
  private static final Map<PALActivity, ActivityHost> activities = new LinkedHashMap<>();
  private static final Map<Integer, Long> connections = new HashMap<>();
  private static long nextHost = 1, nextConnection = 1;
  private static DisplayManager displayManager;
  private static volatile DisplayRecord[] displays = new DisplayRecord[0];
  private static Class<? extends PALActivity> activityClass;
  private static boolean applicationActive, applicationVisible;

  static final class DisplayRecord {
    final int id, width, height, rotation, currentMode;
    final long connection;
    final byte[] name;
    final float density;
    final boolean interactive, presentation;
    final int[] modes;
    final float[] rates;
    DisplayRecord(Display display, long connection, Context context) {
      id = display.getDisplayId();
      this.connection = connection;
      name = display.getName().getBytes(StandardCharsets.UTF_8);
      android.graphics.Point size = new android.graphics.Point();
      display.getRealSize(size);
      width = size.x;
      height = size.y;
      density = context.createDisplayContext(display).getResources().getDisplayMetrics().density;
      rotation = display.getRotation();
      currentMode = display.getMode().getModeId();
      presentation = (display.getFlags() & Display.FLAG_PRESENTATION) != 0;
      interactive = id == Display.DEFAULT_DISPLAY
          || context.getPackageManager().hasSystemFeature(
              PackageManager.FEATURE_ACTIVITIES_ON_SECONDARY_DISPLAYS);
      Display.Mode[] supported = display.getSupportedModes();
      modes = new int[supported.length * 3];
      rates = new float[supported.length];
      for (int i = 0; i < supported.length; i++) {
        modes[3 * i] = supported[i].getModeId();
        modes[3 * i + 1] = supported[i].getPhysicalWidth();
        modes[3 * i + 2] = supported[i].getPhysicalHeight();
        rates[i] = supported[i].getRefreshRate();
      }
    }
  }
  public static DisplayRecord[] displayRecords() {
    return displays;
  }
  private static final DisplayManager.DisplayListener displayListener =
      new DisplayManager.DisplayListener() {
        @Override
        public void onDisplayAdded(int id) {
          connections.remove(id);
          refreshDisplays();
        }
        @Override
        public void onDisplayRemoved(int id) {
          connections.remove(id);
          for (PresentationHost p : new ArrayList<>(presentations.values()))
            if (p.display == id)
              p.dismiss();
          refreshDisplays();
        }
        @Override
        public void onDisplayChanged(int id) {
          refreshDisplays();
          for (Slot s : slots.values()) s.report();
        }
      };
  private static void refreshDisplays() {
    if (displayManager == null || PALHost.context == null)
      return;
    ArrayList<DisplayRecord> records = new ArrayList<>();
    Set<Integer> seen = new HashSet<>();
    for (Display display : displayManager.getDisplays()) {
      if (!display.isValid())
        continue;
      int id = display.getDisplayId();
      seen.add(id);
      long connection = connections.computeIfAbsent(id, key -> nextConnection++);
      records.add(new DisplayRecord(display, connection, PALHost.context));
    }
    connections.keySet().retainAll(seen);
    displays = records.toArray(new DisplayRecord[0]);
    nativeDisplaysChanged();
  }
  private static Display display(int id) {
    return displayManager == null ? null : displayManager.getDisplay(id);
  }
  private static boolean permitted(int id, Intent intent) {
    if (id == Display.DEFAULT_DISPLAY)
      return true;
    ActivityManager manager = PALHost.context.getSystemService(ActivityManager.class);
    return manager != null && manager.isActivityStartAllowedOnDisplay(PALHost.context, id, intent);
  }

  static void attach(PALActivity activity) {
    if (displayManager == null) {
      nativeBind();
      activityClass = activity.getClass();
      displayManager = activity.getSystemService(DisplayManager.class);
      if (displayManager != null)
        displayManager.registerDisplayListener(displayListener, PALHost.main);
      refreshDisplays();
    }
    ActivityHost host = new ActivityHost(activity);
    activities.put(activity, host);
    long id = activity.getIntent().getLongExtra(WINDOW_ID, 0);
    Request launch = pending.remove(id);
    if (launch != null) {
      if (activity.getDisplay() == null || activity.getDisplay().getDisplayId() != launch.display) {
        complete(launch, 5);
        activity.finish();
        return;
      }
      bindActivityTree(launch, host);
    } else if (id != 0) {
      Slot previous = slots.get(id);
      if (previous != null && previous.activity == null)
        bindActivityTree(previous.request.withSerial(0), host);
      else if (previous == null && !host.primary)
        activity.finish();
    }
  }
  static void detach(PALActivity activity, boolean recreating) {
    ActivityHost host = activities.remove(activity);
    if (host != null) {
      for (Slot s : new ArrayList<>(slots.values())) {
        if (s.activity != host)
          continue;
        s.report(false);
        if (recreating) {
          s.activity = null;
          s.view = null;
          s.container = null;
        } else {
          slots.remove(s.id);
          AndroidAccessibility.removeWindow(s.id);
          nativeEvent(s.id, s.token, 1);
        }
      }
    }
    aggregate();
  }
  private static void reportHost(ActivityHost host) {
    for (Slot s : slots.values())
      if (s.activity == host)
        s.report();
  }
  static void visible(PALActivity activity, boolean visible) {
    ActivityHost h = activities.get(activity);
    if (h != null) {
      h.visible = visible;
      reportHost(h);
    }
    aggregate();
  }
  static void resumed(PALActivity activity, boolean resumed) {
    ActivityHost h = activities.get(activity);
    if (h != null) {
      h.resumed = resumed;
      reportHost(h);
    }
    aggregate();
  }
  static void focus(PALActivity activity, boolean focused) {
    ActivityHost h = activities.get(activity);
    if (h != null) {
      h.focused = focused;
      reportHost(h);
    }
    aggregate();
  }
  static void configuration(PALActivity activity) {
    refreshDisplays();
    ActivityHost h = activities.get(activity);
    if (h != null)
      reportHost(h);
  }
  static boolean closeRequested(PALActivity activity) {
    ActivityHost h = activities.get(activity);
    if (h == null || h.slot == null)
      return false;
    nativeEvent(h.slot.id, h.slot.token, 1);
    return true;
  }
  static void memoryWarning() {
    nativeApplication(23, true);
  }
  static void applicationFinished() {
    PALHost.main.post(() -> {
      for (PALActivity activity : new ArrayList<>(activities.keySet())) activity.finish();
    });
  }
  private static void aggregate() {
    boolean active = false, visible = false;
    for (ActivityHost h : activities.values()) {
      active |= h.resumed;
      visible |= h.visible;
    }
    for (PresentationHost p : presentations.values()) visible |= p.isShowing();
    if (active != applicationActive) {
      applicationActive = active;
      nativeApplication(21, active);
    }
    if (visible != applicationVisible) {
      applicationVisible = visible;
      nativeApplication(22, !visible);
      PALHost.background(!visible);
    }
  }

  private static final class Request {
    final int operation, display, role, flags;
    final long id, scene, serial, parent;
    final double x, y, width, height;
    final String title;
    Request(int operation, long id, long scene, long serial, int display, int role, long parent,
        double x, double y, double width, double height, int flags, String title) {
      this.operation = operation;
      this.id = id;
      this.scene = scene;
      this.serial = serial;
      this.display = display;
      this.role = role;
      this.parent = parent;
      this.x = x;
      this.y = y;
      this.width = width;
      this.height = height;
      this.flags = flags;
      this.title = title;
    }
    Request withSerial(long serial) {
      return new Request(
          operation, id, scene, serial, display, role, parent, x, y, width, height, flags, title);
    }
  }
  public static void request(int operation, long id, long scene, long serial, int display, int role,
      long parent, double x, double y, double width, double height, int flags, byte[] title) {
    Request r = new Request(operation, id, scene, serial, display, role, parent, x, y, width,
        height, flags, title == null ? "" : new String(title, StandardCharsets.UTF_8));
    PALHost.main.post(() -> {
      try {
        handle(r);
      } catch (SecurityException e) {
        complete(r, 5);
      } catch (RuntimeException e) {
        android.util.Log.w("TunkiPlatform", "Window request failed", e);
        complete(r, 4);
      }
    });
  }
  private static void complete(Request r, int status) {
    if (r.serial != 0)
      nativeComplete(r.id, r.serial, status);
  }
  private static final class ActivityHost {
    final PALActivity activity;
    final FrameLayout root;
    final boolean primary;
    boolean visible, resumed, focused;
    Slot slot;
    ActivityHost(PALActivity activity) {
      this.activity = activity;
      primary = activities.isEmpty()
          || activity.getIntent().getBooleanExtra("org.tunki.platform.primary", false);
      activity.getIntent().putExtra("org.tunki.platform.primary", primary);
      root = new FrameLayout(activity);
      activity.setContentView(root);
      root.setOnApplyWindowInsetsListener((view, insets) -> {
        android.graphics.Insets bars = insets.getInsets(WindowInsets.Type.systemBars()
            | WindowInsets.Type.displayCutout() | WindowInsets.Type.ime());
        view.setPadding(bars.left, bars.top, bars.right, bars.bottom);
        return insets;
      });
    }
  }
  private static final class PresentationHost extends Presentation {
    final long scene;
    final int display;
    final FrameLayout root;
    PresentationHost(long scene, Display output) {
      super(PALHost.context, output);
      this.scene = scene;
      display = output.getDisplayId();
      root = new FrameLayout(getContext());
    }
    @Override
    protected void onCreate(Bundle saved) {
      super.onCreate(saved);
      setContentView(root);
      Window w = getWindow();
      if (w != null)
        w.addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
            | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE);
    }
    @Override
    protected void onStop() {
      super.onStop();
      if (presentations.get(scene) == this)
        presentations.remove(scene);
      for (Slot s : new ArrayList<>(slots.values()))
        if (s.presentation == this) {
          s.report(false);
          slots.remove(s.id);
        }
      aggregate();
    }
  }
  private static final class Slot {
    final long id, token, scene;
    Request request;
    final boolean presentationRole;
    ActivityHost activity;
    PresentationHost presentation;
    FrameLayout container;
    PALInputView view;
    boolean visible;
    Slot(Request request, ActivityHost activity, PresentationHost presentation,
        FrameLayout container) {
      this.request = request;
      id = request.id;
      scene = request.scene;
      token = nextHost++;
      this.activity = activity;
      this.presentation = presentation;
      this.container = container;
      presentationRole = (request.flags & 8) != 0;
      visible = (request.flags & 4) != 0;
      Context context = container.getContext();
      nativeHost(id, token);
      view = new PALInputView(context, id, token, !presentationRole, this::report);
      container.addView(view, layout(request, context, activity != null && request.parent == 0));
      view.setVisibility(visible ? View.VISIBLE : View.INVISIBLE);
      if (!presentationRole)
        view.requestFocus();
      if (activity != null && request.parent == 0) {
        activity.slot = this;
        activity.activity.setTitle(request.title);
        activity.activity.getIntent().putExtra(WINDOW_ID, id);
      }
    }
    Window window() {
      return activity != null    ? activity.activity.getWindow()
          : presentation != null ? presentation.getWindow()
                                 : null;
    }
    int displayId() {
      Display display = view == null ? null : view.getDisplay();
      return display == null ? request.display : display.getDisplayId();
    }
    void report() {
      report(view != null && view.isAttachedToWindow());
    }
    int state(boolean showing) {
      if (!showing)
        return 1;
      if (activity == null || request.parent != 0)
        return 0;
      PALActivity host = activity.activity;
      WindowInsets insets = view.getRootWindowInsets();
      if (!host.isInMultiWindowMode() && insets != null
          && !insets.isVisible(WindowInsets.Type.systemBars()))
        return 3;
      if (host.isInMultiWindowMode()) {
        WindowManager manager = host.getWindowManager();
        if (manager.getCurrentWindowMetrics().getBounds().equals(
                manager.getMaximumWindowMetrics().getBounds()))
          return 2;
      }
      return 0;
    }
    void report(boolean ready) {
      if (view == null)
        return;
      int[] xy = new int[2];
      view.getLocationOnScreen(xy);
      float density = view.getResources().getDisplayMetrics().density;
      if (density <= 0)
        density = 1;
      boolean showing =
          ready && visible && view.isShown() && (activity == null || activity.visible);
      boolean focused =
          ready && !presentationRole && activity != null && activity.focused && view.hasFocus();
      nativeState(id, token, displayId(), xy[0] / density, xy[1] / density,
          view.getWidth() / density, view.getHeight() / density, density, ready, showing, focused,
          state(showing));
    }
    void close(boolean finishActivity) {
      report(false);
      if (view != null) {
        container.removeView(view);
        view = null;
      }
      if (activity != null && activity.slot == this) {
        activity.slot = null;
        if (finishActivity)
          activity.activity.finish();
      }
      if (presentation != null && presentation.root.getChildCount() == 0)
        presentation.dismiss();
    }
  }
  private static FrameLayout.LayoutParams layout(Request r, Context context, boolean topLevel) {
    if (topLevel)
      return new FrameLayout.LayoutParams(-1, -1);
    float scale = context.getResources().getDisplayMetrics().density;
    int w = Math.max(1, (int) Math.round(r.width * scale)),
        h = Math.max(1, (int) Math.round(r.height * scale));
    FrameLayout.LayoutParams params = new FrameLayout.LayoutParams(w, h);
    params.leftMargin = (int) Math.round(r.x * scale);
    params.topMargin = (int) Math.round(r.y * scale);
    return params;
  }
  private static void bindSlot(Request r, ActivityHost activity, PresentationHost presentation) {
    FrameLayout root = activity != null ? activity.root : presentation.root;
    Slot previous = slots.get(r.id);
    Slot s = new Slot(r, activity, presentation, root);
    slots.put(r.id, s);
    AndroidAccessibility.attachWindow(r.id, s.view);
    if (previous != null)
      previous.close(previous.activity != null && previous.activity != activity);
    s.report();
    complete(r, 0);
    aggregate();
  }
  private static void bindActivityTree(Request root, ActivityHost host) {
    ArrayList<Slot> children = new ArrayList<>();
    Slot previous = slots.get(root.id);
    for (Slot child : slots.values()) {
      if (child.request.parent != 0
          && child.activity == (previous == null ? null : previous.activity)
          && child.scene == root.scene) {
        long parent = child.request.parent;
        while (parent != 0 && parent != root.id) {
          Slot ancestor = slots.get(parent);
          parent = ancestor == null ? 0 : ancestor.request.parent;
        }
        if (parent == root.id)
          children.add(child);
      }
    }
    bindSlot(root, host, null);
    for (Slot child : children) bindSlot(child.request.withSerial(0), host, null);
  }
  private static void create(Request r) {
    if ((r.flags & 8) != 0) {
      Display d = display(r.display);
      if (d == null || !d.isValid()) {
        complete(r, 7);
        return;
      }
      if ((d.getFlags() & Display.FLAG_PRESENTATION) == 0) {
        complete(r, 1);
        return;
      }
      PresentationHost p = presentations.get(r.scene);
      if (p == null || p.display != r.display) {
        if (p != null)
          p.dismiss();
        p = new PresentationHost(r.scene, d);
        presentations.put(r.scene, p);
        try {
          p.show();
          if (p.getWindow() != null)
            p.getWindow().setLayout(-1, -1);
        } catch (WindowManager.InvalidDisplayException e) {
          presentations.remove(r.scene);
          complete(r, 5);
          return;
        }
      }
      bindSlot(r, null, p);
      return;
    }
    if (r.parent != 0) {
      Slot parent = slots.get(r.parent);
      if (parent == null || parent.view == null) {
        complete(r, 4);
        return;
      }
      bindSlot(r, parent.activity, parent.presentation);
      return;
    }
    for (ActivityHost h : activities.values())
      if (h.slot == null && h.activity.getDisplay() != null
          && h.activity.getDisplay().getDisplayId() == r.display) {
        bindSlot(r, h, null);
        return;
      }
    if (activityClass == null) {
      complete(r, 4);
      return;
    }
    Intent intent =
        new Intent(PALHost.context, activityClass)
            .putExtra(WINDOW_ID, r.id)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_MULTIPLE_TASK);
    if (!permitted(r.display, intent)) {
      complete(r, 5);
      return;
    }
    ActivityOptions opts = ActivityOptions.makeBasic().setLaunchDisplayId(r.display);
    Display d = display(r.display);
    if (d != null) {
      float scale =
          PALHost.context.createDisplayContext(d).getResources().getDisplayMetrics().density;
      int x = (int) Math.round(r.x * scale), y = (int) Math.round(r.y * scale);
      opts.setLaunchBounds(new Rect(
          x, y, x + (int) Math.round(r.width * scale), y + (int) Math.round(r.height * scale)));
    }
    pending.put(r.id, r);
    try {
      PALHost.context.startActivity(intent, opts.toBundle());
    } catch (RuntimeException e) {
      pending.remove(r.id);
      throw e;
    }
    PALHost.main.postDelayed(() -> {
      Request current = pending.get(r.id);
      if (current != null && current.serial == r.serial) {
        pending.remove(r.id);
        complete(current, 4);
      }
    }, 5000);
  }
  private static void handle(Request r) {
    Slot s = slots.get(r.id);
    Request launch = pending.get(r.id);
    if (launch != null
        && (r.operation == FRAME || r.operation == VISIBLE || r.operation == TITLE)) {
      pending.put(r.id,
          new Request(launch.operation, launch.id, launch.scene, launch.serial, launch.display,
              launch.role, launch.parent, r.operation == FRAME ? r.x : launch.x,
              r.operation == FRAME ? r.y : launch.y, r.operation == FRAME ? r.width : launch.width,
              r.operation == FRAME ? r.height : launch.height,
              r.operation == VISIBLE ? (r.flags != 0 ? launch.flags | 4 : launch.flags & ~4)
                                     : launch.flags,
              r.operation == TITLE ? r.title : launch.title));
      if (s == null)
        return;
    }
    switch (r.operation) {
      case CREATE:
        create(r);
        break;
      case DESTROY:
        pending.remove(r.id);
        if (s != null) {
          slots.remove(r.id);
          s.close(s.activity != null && s.activity.slot == s && !s.activity.primary);
        }
        AndroidAccessibility.removeWindow(r.id);
        complete(r, 0);
        break;
      case ASSIGN:
        if (s != null && s.displayId() == r.display) {
          complete(r, 0);
          break;
        }
        if (s != null && (s.presentationRole || s.request.parent != 0)) {
          slots.remove(r.id);
          s.close(false);
        }
        create(r);
        break;
      case FRAME:
        if (s != null) {
          Request old = s.request;
          s.request = new Request(old.operation, old.id, old.scene, old.serial, old.display,
              old.role, old.parent, r.x, r.y, r.width, r.height, old.flags, old.title);
          if (s.view != null && (s.presentationRole || s.request.parent != 0))
            s.view.setLayoutParams(layout(r, s.view.getContext(), false));
        }
        break;
      case VISIBLE:
        if (s != null) {
          s.visible = r.flags != 0;
          Request old = s.request;
          s.request = new Request(old.operation, old.id, old.scene, old.serial, old.display,
              old.role, old.parent, old.x, old.y, old.width, old.height,
              s.visible ? old.flags | 4 : old.flags & ~4, old.title);
          if (s.view != null) {
            s.view.setVisibility(s.visible ? View.VISIBLE : View.INVISIBLE);
            s.report();
          }
        }
        break;
      case TITLE:
        if (s != null) {
          Request old = s.request;
          s.request = new Request(old.operation, old.id, old.scene, old.serial, old.display,
              old.role, old.parent, old.x, old.y, old.width, old.height, old.flags, r.title);
          if (s.activity != null && old.parent == 0)
            s.activity.activity.setTitle(r.title);
        }
        break;
      case STATE:
        if (s != null && s.window() != null) {
          if (r.flags == 1 && s.activity != null)
            s.activity.activity.moveTaskToBack(true);
          else {
            WindowInsetsController insets = s.window().getInsetsController();
            if (insets != null) {
              if (r.flags == 3)
                insets.hide(WindowInsets.Type.systemBars());
              else
                insets.show(WindowInsets.Type.systemBars());
            }
          }
        }
        break;
      case ACTIVATE:
        if (s != null && s.view != null)
          s.view.requestFocus();
        break;
      case MODE:
        if (s == null || s.view == null || s.window() == null) {
          complete(r, 4);
          break;
        }
        WindowManager.LayoutParams params = s.window().getAttributes();
        params.preferredDisplayModeId = r.flags;
        s.window().setAttributes(params);
        if (s.view.getHolder().getSurface().isValid())
          s.view.getHolder().getSurface().setFrameRate(
              (float) r.x, android.view.Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
        complete(r, 0);
        break;
      case IME_BEGIN:
        if (s != null && s.view != null)
          s.view.beginText(r.flags);
        break;
      case IME_END:
        if (s != null && s.view != null)
          s.view.endText();
        break;
      case IME_PURPOSE:
        if (s != null && s.view != null)
          s.view.setPurpose(r.flags);
        break;
      case IME_CARET:
        if (s != null && s.view != null)
          s.view.setCaret(r.x, r.y, r.width, r.height);
        break;
      case IME_SURROUNDING:
        if (s != null && s.view != null)
          s.view.setSurrounding(r.title, (int) r.x, (int) r.y);
        break;
      case POINTER_LOCK:
        if (s != null && s.view != null) {
          if (r.flags != 0)
            s.view.requestPointerCapture();
          else
            s.view.releasePointerCapture();
        }
        break;
      case SCENE_DESTROY:
        PresentationHost p = presentations.remove(r.scene);
        if (p != null)
          p.dismiss();
        break;
      case INPUT_START:
        NativeInput.start(r.id);
        break;
      case INPUT_STOP:
        NativeInput.stop();
        break;
      case SENSOR_START:
        NativeInput.startSensor(r.id, r.role, r.x);
        break;
      case SENSOR_STOP:
        NativeInput.stopSensor(r.role);
        break;
      case RUMBLE:
        NativeInput.rumble(r.id, r.x, r.y, r.width);
        break;
      case CURSOR:
        if (s != null && s.view != null)
          s.view.setCursor(r.flags);
        break;
      case DROP_TYPES:
        if (s != null && s.view != null)
          s.view.acceptTextDrops = r.flags != 0;
        break;
      case LIMITS:
        if (s != null && s.view != null) {
          float density = s.view.getResources().getDisplayMetrics().density;
          s.view.setMinimumWidth((int) (r.x * density));
          s.view.setMinimumHeight((int) (r.y * density));
        }
        break;
      default:
        complete(r, 1);
    }
  }
  static View view(long id) {
    Slot s = slots.get(id);
    return s == null ? null : s.view;
  }
  public static byte[] copyClipboard() {
    ClipboardManager manager = PALHost.context.getSystemService(ClipboardManager.class);
    if (manager == null || !manager.hasPrimaryClip())
      return null;
    ClipData clip = manager.getPrimaryClip();
    if (clip == null || clip.getItemCount() == 0)
      return null;
    CharSequence text = clip.getItemAt(0).coerceToText(PALHost.context);
    return text == null ? null : text.toString().getBytes(StandardCharsets.UTF_8);
  }
  public static boolean setClipboard(byte[] bytes) {
    ClipboardManager manager = PALHost.context.getSystemService(ClipboardManager.class);
    if (manager == null)
      return false;
    manager.setPrimaryClip(ClipData.newPlainText("", new String(bytes, StandardCharsets.UTF_8)));
    return true;
  }
  public static boolean hasSensor(int kind) {
    return NativeInput.hasSensor(kind);
  }
}
