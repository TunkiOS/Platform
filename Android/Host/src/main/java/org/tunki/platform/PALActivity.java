package org.tunki.platform;

import android.content.Intent;
import android.content.res.Configuration;
import android.os.Bundle;
import android.view.View;
import android.view.WindowInsets;
import org.libsdl.app.SDLActivity;

/** An example host for the shared SDL and Android PAL providers. */
public class PALActivity extends SDLActivity {
    @Override protected String[] getLibraries() {
        return new String[] {"SDL3", platformLibrary(), "main"};
    }
    /** Override to return TunkiPlatformAndroid when using the SwiftPM development product. */
    protected String platformLibrary() { return "TunkiPlatform"; }
    @Override protected void onCreate(Bundle state) {
        PALHost.attach(this);
        super.onCreate(state);
        View content = findViewById(android.R.id.content);
        content.setOnApplyWindowInsetsListener((view, insets) -> {
            int bottom = insets.getInsets(WindowInsets.Type.ime()).bottom;
            view.setPadding(0, 0, 0, bottom);
            return insets;
        });
        PALHost.receiveIntent(getIntent());
    }
    @Override protected void onResume() { super.onResume(); PALHost.background(false); }
    @Override protected void onPause() { PALHost.background(true); super.onPause(); }
    @Override protected void onDestroy() { PALHost.detach(this); super.onDestroy(); }
    @Override public void onConfigurationChanged(Configuration config) { super.onConfigurationChanged(config); PALHost.emit("desktop.appearance"); }
    @Override protected void onNewIntent(Intent intent) { super.onNewIntent(intent); setIntent(intent); PALHost.receiveIntent(intent); }
    @Override public void onRequestPermissionsResult(int code, String[] permissions, int[] result) {
        super.onRequestPermissionsResult(code, permissions, result);
        PALHost.permissionResult(code);
    }
    @Override protected void onActivityResult(int code, int result, Intent data) {
        if (!PALHost.activityResult(code, result, data)) super.onActivityResult(code, result, data);
    }
}
