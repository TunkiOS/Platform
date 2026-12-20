package org.tunki.platform;

import android.content.Context;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.hardware.input.InputManager;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.Map;

/** Gamepads and sensors are process-scoped and independent of the current Activity. */
final class NativeInput {
  private NativeInput() {}
  private static long generation, next = 1;
  private static InputManager manager;
  private static SensorManager sensors;
  private static final Map<Integer, Pad> pads = new HashMap<>();
  private static final Map<Integer, SensorEventListener> listeners = new HashMap<>();
  private static final int[] types = {Sensor.TYPE_ACCELEROMETER, Sensor.TYPE_GYROSCOPE,
      Sensor.TYPE_MAGNETIC_FIELD, Sensor.TYPE_PRESSURE, Sensor.TYPE_LIGHT};
  private static class Pad {
    final long id = next++;
    final InputDevice device;
    int buttons;
    double lx, ly, rx, ry, lt, rt;
    Pad(InputDevice device) {
      this.device = device;
    }
    void report() {
      NativeWindows.nativeGamepadState(generation, id, buttons, lx, ly, rx, ry, lt, rt);
    }
  }
  private static boolean gamepad(InputDevice device) {
    return device != null
        && ((device.getSources() & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
            || (device.getSources() & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK);
  }
  private static final InputManager.InputDeviceListener listener =
      new InputManager.InputDeviceListener() {
        @Override
        public void onInputDeviceAdded(int id) {
          add(id);
        }
        @Override
        public void onInputDeviceRemoved(int id) {
          Pad p = pads.remove(id);
          if (p != null)
            NativeWindows.nativeGamepad(generation, p.id, null, false);
        }
        @Override
        public void onInputDeviceChanged(int id) {
          onInputDeviceRemoved(id);
          add(id);
        }
      };
  private static void add(int id) {
    if (manager == null)
      return;
    InputDevice device = manager.getInputDevice(id);
    if (!gamepad(device) || pads.containsKey(id))
      return;
    Pad p = new Pad(device);
    pads.put(id, p);
    NativeWindows.nativeGamepad(
        generation, p.id, device.getName().getBytes(StandardCharsets.UTF_8), true);
  }
  static void start(long value) {
    stop();
    generation = value;
    manager = PALHost.context.getSystemService(InputManager.class);
    if (manager == null)
      return;
    manager.registerInputDeviceListener(listener, PALHost.main);
    for (int id : manager.getInputDeviceIds()) add(id);
  }
  static void stop() {
    if (manager != null)
      manager.unregisterInputDeviceListener(listener);
    manager = null;
    pads.clear();
    if (sensors != null)
      for (SensorEventListener listener : listeners.values()) sensors.unregisterListener(listener);
    listeners.clear();
  }
  private static int button(int key) {
    switch (key) {
      case KeyEvent.KEYCODE_BUTTON_A:
        return 1;
      case KeyEvent.KEYCODE_BUTTON_B:
        return 2;
      case KeyEvent.KEYCODE_BUTTON_X:
        return 4;
      case KeyEvent.KEYCODE_BUTTON_Y:
        return 8;
      case KeyEvent.KEYCODE_BUTTON_L1:
        return 16;
      case KeyEvent.KEYCODE_BUTTON_R1:
        return 32;
      case KeyEvent.KEYCODE_BUTTON_SELECT:
        return 64;
      case KeyEvent.KEYCODE_BUTTON_START:
        return 128;
      case KeyEvent.KEYCODE_BUTTON_THUMBL:
        return 256;
      case KeyEvent.KEYCODE_BUTTON_THUMBR:
        return 512;
      case KeyEvent.KEYCODE_DPAD_UP:
        return 1024;
      case KeyEvent.KEYCODE_DPAD_DOWN:
        return 2048;
      case KeyEvent.KEYCODE_DPAD_LEFT:
        return 4096;
      case KeyEvent.KEYCODE_DPAD_RIGHT:
        return 8192;
      default:
        return 0;
    }
  }
  static boolean key(KeyEvent event) {
    if (!gamepad(event.getDevice()))
      return false;
    Pad p = pads.get(event.getDeviceId());
    if (p == null)
      return false;
    int bit = button(event.getKeyCode());
    if (bit == 0 && event.getKeyCode() != KeyEvent.KEYCODE_BUTTON_L2
        && event.getKeyCode() != KeyEvent.KEYCODE_BUTTON_R2)
      return false;
    boolean down = event.getAction() == KeyEvent.ACTION_DOWN;
    if (bit != 0) {
      if (down)
        p.buttons |= bit;
      else
        p.buttons &= ~bit;
    } else if (event.getKeyCode() == KeyEvent.KEYCODE_BUTTON_L2)
      p.lt = down ? 1 : 0;
    else
      p.rt = down ? 1 : 0;
    p.report();
    return true;
  }
  private static float axis(MotionEvent event, int code) {
    InputDevice.MotionRange range = event.getDevice().getMotionRange(code, event.getSource());
    if (range == null)
      return 0;
    float value = event.getAxisValue(code);
    if (Math.abs(value) <= range.getFlat())
      return 0;
    return value;
  }
  static boolean motion(MotionEvent event) {
    if ((event.getSource() & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK)
      return false;
    Pad p = pads.get(event.getDeviceId());
    if (p == null)
      return false;
    p.lx = axis(event, MotionEvent.AXIS_X);
    p.ly = axis(event, MotionEvent.AXIS_Y);
    p.rx = axis(event, MotionEvent.AXIS_Z);
    p.ry = axis(event, MotionEvent.AXIS_RZ);
    p.lt = Math.max(axis(event, MotionEvent.AXIS_LTRIGGER), axis(event, MotionEvent.AXIS_BRAKE));
    p.rt = Math.max(axis(event, MotionEvent.AXIS_RTRIGGER), axis(event, MotionEvent.AXIS_GAS));
    p.buttons &= ~(1024 | 2048 | 4096 | 8192);
    float hatX = axis(event, MotionEvent.AXIS_HAT_X), hatY = axis(event, MotionEvent.AXIS_HAT_Y);
    if (hatX < -.5)
      p.buttons |= 4096;
    if (hatX > .5)
      p.buttons |= 8192;
    if (hatY < -.5)
      p.buttons |= 1024;
    if (hatY > .5)
      p.buttons |= 2048;
    p.report();
    return true;
  }
  static void rumble(long id, double low, double high, double seconds) {
    for (Pad p : pads.values())
      if (p.id == id) {
        Vibrator vibrator = p.device.getVibrator();
        int strength = (int) (Math.max(low, high) * 255);
        if (vibrator.hasVibrator() && strength > 0 && seconds > 0)
          vibrator.vibrate(
              VibrationEffect.createOneShot(Math.max(1, (long) (seconds * 1000)), strength));
        else
          vibrator.cancel();
        return;
      }
  }
  private static SensorManager sensorManager() {
    return PALHost.context == null ? null : PALHost.context.getSystemService(SensorManager.class);
  }
  static boolean hasSensor(int kind) {
    SensorManager m = sensorManager();
    return kind >= 0 && kind < types.length && m != null && m.getDefaultSensor(types[kind]) != null;
  }
  static void startSensor(long generation, int kind, double interval) {
    if (!hasSensor(kind))
      return;
    stopSensor(kind);
    sensors = sensorManager();
    Sensor sensor = sensors.getDefaultSensor(types[kind]);
    SensorEventListener listener = new SensorEventListener() {
      @Override
      public void onSensorChanged(SensorEvent event) {
        float[] v = event.values;
        NativeWindows.nativeSensor(generation, kind, event.timestamp / 1e9, v.length > 0 ? v[0] : 0,
            v.length > 1 ? v[1] : 0, v.length > 2 ? v[2] : 0);
      }
      @Override
      public void onAccuracyChanged(Sensor sensor, int accuracy) {}
    };
    listeners.put(kind, listener);
    sensors.registerListener(listener, sensor,
        (int) Math.min(Integer.MAX_VALUE, Math.max(1000, interval * 1e6)), PALHost.main);
  }
  static void stopSensor(int kind) {
    SensorEventListener l = listeners.remove(kind);
    if (l != null && sensors != null)
      sensors.unregisterListener(l);
  }
}
