package org.tunki.platform;

import android.app.Activity;
import android.content.Intent;
import android.content.res.Configuration;
import android.os.Bundle;
import java.util.concurrent.atomic.AtomicBoolean;

/** Ordinary resizable Android Activity. Native application code owns a single
 * PAL thread while each Activity owns its Android UI on the main Looper. */
public class PALActivity extends Activity {
    private static final AtomicBoolean loaded = new AtomicBoolean();
    private static final AtomicBoolean started = new AtomicBoolean();
    private static native int nativeRun(String library, String entry);
    protected String platformLibrary() { return "TunkiPlatform"; }
    protected String applicationLibrary() { return "main"; }
    protected String applicationEntryPoint() { return "TKPApplicationMain"; }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (loaded.compareAndSet(false, true)) {
            System.loadLibrary(platformLibrary());
            System.loadLibrary(applicationLibrary());
        }
        PALHost.attach(this);
        NativeWindows.attach(this);
        PALHost.receiveIntent(getIntent());
        if (started.compareAndSet(false, true)) {
            String library = "lib" + applicationLibrary() + ".so";
            String entry = applicationEntryPoint();
            Thread thread = new Thread(() -> {
                try { nativeRun(library, entry); }
                finally { started.set(false); NativeWindows.applicationFinished(); }
            }, "TunkiPAL");
            thread.start();
        }
    }
    @Override protected void onStart() { super.onStart(); NativeWindows.visible(this, true); }
    @Override protected void onStop() { NativeWindows.visible(this, false); super.onStop(); }
    @Override protected void onResume() { super.onResume(); PALHost.resume(this); NativeWindows.resumed(this, true); }
    @Override protected void onPause() { NativeWindows.resumed(this, false); PALHost.pause(this); super.onPause(); }
    @Override protected void onDestroy() {
        NativeWindows.detach(this, isChangingConfigurations());
        PALHost.detach(this);
        super.onDestroy();
    }
    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        PALHost.focus(this, focused);
        NativeWindows.focus(this, focused);
    }
    @Override public void onConfigurationChanged(Configuration config) {
        super.onConfigurationChanged(config);
        NativeWindows.configuration(this);
        PALHost.emit("desktop.appearance");
    }
    @Override public void onMultiWindowModeChanged(boolean enabled, Configuration config) {
        super.onMultiWindowModeChanged(enabled, config);
        NativeWindows.configuration(this);
    }
    @Override public void onTrimMemory(int level) {
        super.onTrimMemory(level);
        if (level >= TRIM_MEMORY_RUNNING_LOW) NativeWindows.memoryWarning();
    }
    @Override protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        PALHost.receiveIntent(intent);
    }
    @Override public void onRequestPermissionsResult(int code, String[] permissions, int[] result) {
        super.onRequestPermissionsResult(code, permissions, result);
        PALHost.permissionResult(code);
    }
    @Override protected void onActivityResult(int code, int result, Intent data) {
        if (!PALHost.activityResult(code, result, data)) super.onActivityResult(code, result, data);
    }
    @Override public void onBackPressed() {
        if (!NativeWindows.closeRequested(this)) super.onBackPressed();
    }
}
