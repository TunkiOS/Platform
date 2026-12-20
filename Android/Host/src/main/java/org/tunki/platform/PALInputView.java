package org.tunki.platform;

import android.content.Context;
import android.graphics.Rect;
import android.graphics.RectF;
import android.os.Bundle;
import android.text.Editable;
import android.text.InputType;
import android.text.SpannableStringBuilder;
import android.view.DragEvent;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.CursorAnchorInfo;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;
import java.nio.charset.StandardCharsets;
import java.util.HashSet;
import java.util.Set;

/** One logical PAL window's renderable host and input target. */
final class PALInputView extends SurfaceView implements SurfaceHolder.Callback {
  final long id, token;
  private final boolean interactive;
  private final Runnable changed;
  private boolean editing;
  boolean acceptTextDrops;
  private int purpose, mouseButtons;
  private final Set<Integer> touches = new HashSet<>();
  private final Editable surrounding = new SpannableStringBuilder();
  private RectF caret = new RectF();
  private int cursor, anchor;
  PALInputView(Context context, long id, long token, boolean interactive, Runnable changed) {
    super(context);
    this.id = id;
    this.token = token;
    this.interactive = interactive;
    this.changed = changed;
    getHolder().setFormat(android.graphics.PixelFormat.RGBA_8888);
    getHolder().addCallback(this);
    setFocusable(interactive);
    setFocusableInTouchMode(interactive);
    setImportantForAccessibility(
        interactive ? IMPORTANT_FOR_ACCESSIBILITY_YES : IMPORTANT_FOR_ACCESSIBILITY_NO);
    addOnLayoutChangeListener(
        (view, left, top, right, bottom, oldLeft, oldTop, oldRight, oldBottom) -> changed.run());
  }
  float density() {
    float scale = getResources().getDisplayMetrics().density;
    return scale > 0 ? scale : 1;
  }
  @Override
  public void surfaceCreated(SurfaceHolder holder) {
    Rect rect = holder.getSurfaceFrame();
    NativeWindows.nativeSurface(id, token, holder.getSurface(), rect.width(), rect.height());
    changed.run();
  }
  @Override
  public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
    NativeWindows.nativeSurface(id, token, holder.getSurface(), width, height);
    changed.run();
  }
  @Override
  public void surfaceDestroyed(SurfaceHolder holder) {
    cancelPointers();
    NativeWindows.nativeSurface(id, token, null, 0, 0);
  }
  @Override
  protected void onFocusChanged(boolean focused, int direction, Rect old) {
    super.onFocusChanged(focused, direction, old);
    if (!focused)
      cancelPointers();
    if (changed != null)
      changed.run();
  }
  @Override
  protected void onAttachedToWindow() {
    super.onAttachedToWindow();
    if (changed != null)
      changed.run();
  }
  @Override
  protected void onDetachedFromWindow() {
    cancelPointers();
    super.onDetachedFromWindow();
    if (changed != null)
      changed.run();
  }
  private static int modifiers(int meta) {
    return ((meta & KeyEvent.META_SHIFT_ON) != 0 ? 1 : 0)
        | ((meta & KeyEvent.META_CTRL_ON) != 0 ? 2 : 0)
        | ((meta & KeyEvent.META_ALT_ON) != 0 ? 4 : 0)
        | ((meta & KeyEvent.META_META_ON) != 0 ? 8 : 0);
  }
  private static int buttons(int value) {
    return ((value & MotionEvent.BUTTON_PRIMARY) != 0 ? 1 : 0)
        | ((value & MotionEvent.BUTTON_SECONDARY) != 0 ? 2 : 0)
        | ((value & MotionEvent.BUTTON_TERTIARY) != 0 ? 4 : 0);
  }
  private static int kind(MotionEvent event, int i) {
    int tool = event.getToolType(i);
    if (tool == MotionEvent.TOOL_TYPE_MOUSE)
      return 1;
    if (tool == MotionEvent.TOOL_TYPE_STYLUS || tool == MotionEvent.TOOL_TYPE_ERASER)
      return 2;
    return 0;
  }
  private void pointer(MotionEvent event, int index, int phase) {
    int kind = kind(event, index), pointer = kind == 1 ? 0 : event.getPointerId(index) + 1;
    int state = kind == 1                        ? buttons(event.getButtonState())
        : phase == 2 || phase == 3 || phase >= 4 ? 0
                                                 : 1;
    if (kind != 1) {
      if (phase == 0)
        touches.add(pointer);
      if (phase == 2 || phase == 3)
        touches.remove(pointer);
    }
    NativeWindows.nativePointer(id, token, kind, phase, pointer, state,
        event.getX(index) / density(), event.getY(index) / density(), event.getPressure(index),
        modifiers(event.getMetaState()));
  }
  private void cancelPointers() {
    for (int pointer : touches)
      NativeWindows.nativePointer(id, token, 0, 3, pointer, 0, 0, 0, 0, 0);
    touches.clear();
    if (mouseButtons != 0)
      NativeWindows.nativePointer(id, token, 1, 3, 0, 0, 0, 0, 0, 0);
    mouseButtons = 0;
  }
  @Override
  public boolean onTouchEvent(MotionEvent event) {
    if (!interactive)
      return false;
    int action = event.getActionMasked(), index = event.getActionIndex();
    if (kind(event, index) == 1) {
      int now = buttons(event.getButtonState()),
          phase = mouseButtons == 0 && now != 0 ? 0
          : mouseButtons != 0 && now == 0       ? 2
                                                : 1;
      if (action == MotionEvent.ACTION_CANCEL) {
        cancelPointers();
        return true;
      }
      mouseButtons = now;
      pointer(event, index, phase);
      return true;
    }
    switch (action) {
      case MotionEvent.ACTION_DOWN:
      case MotionEvent.ACTION_POINTER_DOWN:
        requestFocus();
        pointer(event, index, 0);
        return true;
      case MotionEvent.ACTION_MOVE:
        for (int i = 0; i < event.getPointerCount(); i++) pointer(event, i, 1);
        return true;
      case MotionEvent.ACTION_UP:
      case MotionEvent.ACTION_POINTER_UP:
        pointer(event, index, 2);
        return true;
      case MotionEvent.ACTION_CANCEL:
        for (int i = 0; i < event.getPointerCount(); i++) pointer(event, i, 3);
        cancelPointers();
        return true;
      default:
        return super.onTouchEvent(event);
    }
  }
  @Override
  public boolean onGenericMotionEvent(MotionEvent event) {
    if (!interactive)
      return false;
    if (NativeInput.motion(event))
      return true;
    int action = event.getActionMasked();
    if (action == MotionEvent.ACTION_SCROLL) {
      NativeWindows.nativeScroll(id, token, event.getX() / density(), event.getY() / density(),
          event.getAxisValue(MotionEvent.AXIS_HSCROLL) * 40,
          event.getAxisValue(MotionEvent.AXIS_VSCROLL) * 40, false, modifiers(event.getMetaState()),
          false);
      return true;
    }
    if (action == MotionEvent.ACTION_HOVER_ENTER || action == MotionEvent.ACTION_HOVER_MOVE
        || action == MotionEvent.ACTION_HOVER_EXIT) {
      pointer(event, 0,
          action == MotionEvent.ACTION_HOVER_ENTER      ? 5
              : action == MotionEvent.ACTION_HOVER_EXIT ? 6
                                                        : 4);
      return true;
    }
    if (action == MotionEvent.ACTION_BUTTON_PRESS || action == MotionEvent.ACTION_BUTTON_RELEASE) {
      int now = buttons(event.getButtonState()),
          phase = mouseButtons == 0 && now != 0 ? 0
          : mouseButtons != 0 && now == 0       ? 2
                                                : 1;
      mouseButtons = now;
      pointer(event, 0, phase);
      return true;
    }
    return super.onGenericMotionEvent(event);
  }
  @Override
  public boolean onCapturedPointerEvent(MotionEvent event) {
    if (!interactive)
      return false;
    if (event.getActionMasked() == MotionEvent.ACTION_MOVE) {
      NativeWindows.nativeScroll(
          id, token, 0, 0, event.getX(), event.getY(), true, modifiers(event.getMetaState()), true);
      return true;
    }
    return onGenericMotionEvent(event);
  }
  // Android keycodes and Linux evdev scan codes map to the USB keyboard
  // usage page. Prefer the physical scan code when the device exposes it.
  private static int usage(KeyEvent e) {
    int scan = e.getScanCode();
    switch (scan) {
      case 1:
        return 41;
      case 2:
        return 30;
      case 3:
        return 31;
      case 4:
        return 32;
      case 5:
        return 33;
      case 6:
        return 34;
      case 7:
        return 35;
      case 8:
        return 36;
      case 9:
        return 37;
      case 10:
        return 38;
      case 11:
        return 39;
      case 12:
        return 45;
      case 13:
        return 46;
      case 14:
        return 42;
      case 15:
        return 43;
      case 16:
        return 20;
      case 17:
        return 26;
      case 18:
        return 8;
      case 19:
        return 21;
      case 20:
        return 23;
      case 21:
        return 28;
      case 22:
        return 24;
      case 23:
        return 12;
      case 24:
        return 18;
      case 25:
        return 19;
      case 26:
        return 47;
      case 27:
        return 48;
      case 28:
        return 40;
      case 29:
        return 224;
      case 30:
        return 4;
      case 31:
        return 22;
      case 32:
        return 7;
      case 33:
        return 9;
      case 34:
        return 10;
      case 35:
        return 11;
      case 36:
        return 13;
      case 37:
        return 14;
      case 38:
        return 15;
      case 39:
        return 51;
      case 40:
        return 52;
      case 41:
        return 53;
      case 42:
        return 225;
      case 43:
        return 49;
      case 44:
        return 29;
      case 45:
        return 27;
      case 46:
        return 6;
      case 47:
        return 25;
      case 48:
        return 5;
      case 49:
        return 17;
      case 50:
        return 16;
      case 51:
        return 54;
      case 52:
        return 55;
      case 53:
        return 56;
      case 54:
        return 229;
      case 55:
        return 85;
      case 56:
        return 226;
      case 57:
        return 44;
      case 58:
        return 57;
      case 97:
        return 228;
      case 100:
        return 230;
      case 102:
        return 74;
      case 103:
        return 82;
      case 104:
        return 75;
      case 105:
        return 80;
      case 106:
        return 79;
      case 107:
        return 77;
      case 108:
        return 81;
      case 109:
        return 78;
      case 110:
        return 73;
      case 111:
        return 76;
      case 125:
        return 227;
      case 126:
        return 231;
      default:
        if (scan >= 59 && scan <= 68)
          return 58 + scan - 59;
        if (scan == 87)
          return 68;
        if (scan == 88)
          return 69;
    }
    int code = e.getKeyCode();
    if (code >= KeyEvent.KEYCODE_A && code <= KeyEvent.KEYCODE_Z)
      return 4 + code - KeyEvent.KEYCODE_A;
    if (code >= KeyEvent.KEYCODE_1 && code <= KeyEvent.KEYCODE_9)
      return 30 + code - KeyEvent.KEYCODE_1;
    if (code >= KeyEvent.KEYCODE_F1 && code <= KeyEvent.KEYCODE_F12)
      return 58 + code - KeyEvent.KEYCODE_F1;
    switch (code) {
      case KeyEvent.KEYCODE_0:
        return 39;
      case KeyEvent.KEYCODE_ENTER:
        return 40;
      case KeyEvent.KEYCODE_ESCAPE:
        return 41;
      case KeyEvent.KEYCODE_DEL:
        return 42;
      case KeyEvent.KEYCODE_TAB:
        return 43;
      case KeyEvent.KEYCODE_SPACE:
        return 44;
      case KeyEvent.KEYCODE_MINUS:
        return 45;
      case KeyEvent.KEYCODE_EQUALS:
        return 46;
      case KeyEvent.KEYCODE_LEFT_BRACKET:
        return 47;
      case KeyEvent.KEYCODE_RIGHT_BRACKET:
        return 48;
      case KeyEvent.KEYCODE_BACKSLASH:
        return 49;
      case KeyEvent.KEYCODE_SEMICOLON:
        return 51;
      case KeyEvent.KEYCODE_APOSTROPHE:
        return 52;
      case KeyEvent.KEYCODE_GRAVE:
        return 53;
      case KeyEvent.KEYCODE_COMMA:
        return 54;
      case KeyEvent.KEYCODE_PERIOD:
        return 55;
      case KeyEvent.KEYCODE_SLASH:
        return 56;
      case KeyEvent.KEYCODE_CAPS_LOCK:
        return 57;
      case KeyEvent.KEYCODE_DPAD_RIGHT:
        return 79;
      case KeyEvent.KEYCODE_DPAD_LEFT:
        return 80;
      case KeyEvent.KEYCODE_DPAD_DOWN:
        return 81;
      case KeyEvent.KEYCODE_DPAD_UP:
        return 82;
      case KeyEvent.KEYCODE_CTRL_LEFT:
        return 224;
      case KeyEvent.KEYCODE_SHIFT_LEFT:
        return 225;
      case KeyEvent.KEYCODE_ALT_LEFT:
        return 226;
      case KeyEvent.KEYCODE_META_LEFT:
        return 227;
      case KeyEvent.KEYCODE_CTRL_RIGHT:
        return 228;
      case KeyEvent.KEYCODE_SHIFT_RIGHT:
        return 229;
      case KeyEvent.KEYCODE_ALT_RIGHT:
        return 230;
      case KeyEvent.KEYCODE_META_RIGHT:
        return 231;
      case KeyEvent.KEYCODE_FORWARD_DEL:
        return 76;
      case KeyEvent.KEYCODE_MOVE_HOME:
        return 74;
      case KeyEvent.KEYCODE_MOVE_END:
        return 77;
      default:
        return 0;
    }
  }
  @Override
  public boolean dispatchKeyEvent(KeyEvent event) {
    if (!interactive)
      return false;
    if (NativeInput.key(event))
      return true;
    int usage = usage(event);
    if (usage == 0)
      return super.dispatchKeyEvent(event);
    boolean down = event.getAction() == KeyEvent.ACTION_DOWN;
    int character = event.getUnicodeChar();
    byte[] text = character > 0 && Character.isValidCodePoint(character)
        ? new String(Character.toChars(character)).getBytes(StandardCharsets.UTF_8)
        : null;
    NativeWindows.nativeKey(
        id, token, usage, down, event.getRepeatCount() > 0, modifiers(event.getMetaState()), text);
    if (down && editing && text != null && !event.isCtrlPressed() && !event.isAltPressed()
        && !event.isMetaPressed())
      NativeWindows.nativeText(id, token, text, 0, 0, false);
    return true;
  }
  private InputMethodManager ime() {
    return getContext().getSystemService(InputMethodManager.class);
  }
  void beginText(int purpose) {
    this.purpose = purpose;
    editing = true;
    requestFocus();
    InputMethodManager manager = ime();
    if (manager != null) {
      manager.restartInput(this);
      manager.showSoftInput(this, InputMethodManager.SHOW_IMPLICIT);
    }
  }
  void endText() {
    editing = false;
    InputMethodManager manager = ime();
    if (manager != null)
      manager.hideSoftInputFromWindow(getWindowToken(), 0);
  }
  void setPurpose(int purpose) {
    this.purpose = purpose;
    if (editing && ime() != null)
      ime().restartInput(this);
  }
  void setCaret(double x, double y, double width, double height) {
    caret = new RectF((float) (x * density()), (float) (y * density()),
        (float) ((x + width) * density()), (float) ((y + height) * density()));
    updateCursor();
  }
  void setSurrounding(String text, int cursor, int anchor) {
    surrounding.replace(0, surrounding.length(), text);
    this.cursor = Math.max(0, Math.min(cursor, surrounding.length()));
    this.anchor = Math.max(0, Math.min(anchor, surrounding.length()));
    android.text.Selection.setSelection(surrounding, this.anchor, this.cursor);
    updateCursor();
  }
  private void updateCursor() {
    InputMethodManager manager = ime();
    if (!editing || manager == null)
      return;
    android.graphics.Matrix matrix = new android.graphics.Matrix();
    int[] xy = new int[2];
    getLocationOnScreen(xy);
    matrix.setTranslate(xy[0], xy[1]);
    CursorAnchorInfo.Builder builder = new CursorAnchorInfo.Builder().setMatrix(matrix);
    builder.setSelectionRange(anchor, cursor);
    builder.setInsertionMarkerLocation(caret.left, caret.top, caret.bottom, caret.bottom,
        CursorAnchorInfo.FLAG_HAS_VISIBLE_REGION);
    manager.updateCursorAnchorInfo(this, builder.build());
  }
  @Override
  public boolean onCheckIsTextEditor() {
    return interactive && editing;
  }
  @Override
  public InputConnection onCreateInputConnection(EditorInfo info) {
    if (!interactive || !editing)
      return null;
    switch (purpose) {
      case 1:
        info.inputType = InputType.TYPE_CLASS_NUMBER | InputType.TYPE_NUMBER_FLAG_DECIMAL;
        break;
      case 2:
        info.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_EMAIL_ADDRESS;
        break;
      case 3:
        info.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI;
        break;
      case 4:
        info.inputType = InputType.TYPE_CLASS_PHONE;
        break;
      case 5:
        info.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD;
        break;
      default:
        info.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE;
    }
    info.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI;
    info.initialSelStart = anchor;
    info.initialSelEnd = cursor;
    return new BaseInputConnection(this, true) {
      @Override
      public Editable getEditable() {
        return surrounding;
      }
      @Override
      public boolean commitText(CharSequence text, int newCursorPosition) {
        NativeWindows.nativeText(
            id, token, text.toString().getBytes(StandardCharsets.UTF_8), 0, 0, false);
        return super.commitText(text, newCursorPosition);
      }
      @Override
      public boolean setComposingText(CharSequence text, int newCursorPosition) {
        NativeWindows.nativeText(
            id, token, text.toString().getBytes(StandardCharsets.UTF_8), text.length(), 0, true);
        return super.setComposingText(text, newCursorPosition);
      }
      @Override
      public boolean finishComposingText() {
        NativeWindows.nativeText(id, token, new byte[0], 0, 0, true);
        return super.finishComposingText();
      }
      @Override
      public boolean deleteSurroundingText(int before, int after) {
        for (int i = 0; i < before; i++) {
          NativeWindows.nativeKey(id, token, 42, true, false, 0, null);
          NativeWindows.nativeKey(id, token, 42, false, false, 0, null);
        }
        for (int i = 0; i < after; i++) {
          NativeWindows.nativeKey(id, token, 76, true, false, 0, null);
          NativeWindows.nativeKey(id, token, 76, false, false, 0, null);
        }
        return super.deleteSurroundingText(before, after);
      }
      @Override
      public boolean requestCursorUpdates(int mode) {
        updateCursor();
        return true;
      }
    };
  }
  void setCursor(int shape) {
    int[] types = {android.view.PointerIcon.TYPE_ARROW, android.view.PointerIcon.TYPE_TEXT,
        android.view.PointerIcon.TYPE_HAND, android.view.PointerIcon.TYPE_CROSSHAIR,
        android.view.PointerIcon.TYPE_HORIZONTAL_DOUBLE_ARROW,
        android.view.PointerIcon.TYPE_VERTICAL_DOUBLE_ARROW,
        android.view.PointerIcon.TYPE_TOP_LEFT_DIAGONAL_DOUBLE_ARROW,
        android.view.PointerIcon.TYPE_TOP_RIGHT_DIAGONAL_DOUBLE_ARROW,
        android.view.PointerIcon.TYPE_GRAB, android.view.PointerIcon.TYPE_GRABBING,
        android.view.PointerIcon.TYPE_NO_DROP, android.view.PointerIcon.TYPE_WAIT,
        android.view.PointerIcon.TYPE_NULL};
    if (shape >= 0 && shape < types.length)
      setPointerIcon(android.view.PointerIcon.getSystemIcon(getContext(), types[shape]));
  }
  @Override
  public boolean onDragEvent(DragEvent event) {
    if (!interactive || !acceptTextDrops)
      return false;
    int phase;
    switch (event.getAction()) {
      case DragEvent.ACTION_DRAG_STARTED:
        phase = 0;
        break;
      case DragEvent.ACTION_DRAG_LOCATION:
      case DragEvent.ACTION_DRAG_ENTERED:
        phase = 1;
        break;
      case DragEvent.ACTION_DROP:
        phase = 2;
        break;
      case DragEvent.ACTION_DRAG_EXITED:
      case DragEvent.ACTION_DRAG_ENDED:
        phase = 3;
        break;
      default:
        return false;
    }
    byte[] data = null;
    if (event.getClipData() != null && event.getClipData().getItemCount() != 0) {
      CharSequence value = event.getClipData().getItemAt(0).coerceToText(getContext());
      if (value != null)
        data = value.toString().getBytes(StandardCharsets.UTF_8);
    }
    NativeWindows.nativeDrag(
        id, token, phase, event.getX() / density(), event.getY() / density(), data);
    return true;
  }
}
