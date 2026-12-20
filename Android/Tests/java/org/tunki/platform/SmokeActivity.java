package org.tunki.platform;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.MediaStore;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.media.ImageReader;
import android.media.Image;
import android.graphics.PixelFormat;
import android.os.Bundle;
import android.os.Handler;
import java.nio.ByteBuffer;

/** Drives the real ContentResolver provider without asking the device owner to select a file. */
public final class SmokeActivity extends PALActivity {
    private static VirtualDisplay external;
    private static ImageReader pixels;
    private static boolean created, releasing;
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (created) return;
        created = true;
        try {
            pixels = ImageReader.newInstance(640, 480, PixelFormat.RGBA_8888, 3);
            Handler main = new Handler(getMainLooper());
            pixels.setOnImageAvailableListener(reader -> {
                try (Image image = reader.acquireLatestImage()) {
                    if (image == null || releasing) return;
                    Image.Plane plane = image.getPlanes()[0];
                    ByteBuffer data = plane.getBuffer();
                    int pos = 120 * plane.getRowStride() + 120 * plane.getPixelStride();
                    if (data.limit() > pos + 2 && (data.get(pos)&255)>200 &&
                        (data.get(pos+1)&255)<50 && (data.get(pos+2)&255)<50) {
                        releasing = true;
                        main.postDelayed(() -> {
                            if (external != null) { external.release(); external = null; }
                            if (pixels != null) { pixels.close(); pixels = null; }
                            main.postDelayed(() -> {
                                pixels = ImageReader.newInstance(640,480,PixelFormat.RGBA_8888,3);
                                pixels.setOnImageAvailableListener(replacementReader -> {
                                    try (Image ignored = replacementReader.acquireLatestImage()) {}
                                }, main);
                                external = getSystemService(DisplayManager.class).createVirtualDisplay(
                                    "TKP smoke replacement",640,480,160,pixels.getSurface(),
                                    DisplayManager.VIRTUAL_DISPLAY_FLAG_OWN_CONTENT_ONLY | DisplayManager.VIRTUAL_DISPLAY_FLAG_PRESENTATION);
                            },500);
                        }, 500);
                    }
                }
            }, main);
            DisplayManager manager = getSystemService(DisplayManager.class);
            external = manager.createVirtualDisplay("TKP smoke presentation",640,480,160,pixels.getSurface(),
                DisplayManager.VIRTUAL_DISPLAY_FLAG_OWN_CONTENT_ONLY | DisplayManager.VIRTUAL_DISPLAY_FLAG_PRESENTATION);
        } catch (RuntimeException error) {
            android.util.Log.w("TKPSmoke","Virtual display unavailable",error);
        }
    }
    @Override protected void onDestroy() {
        if (isFinishing() && getIntent().getBooleanExtra("org.tunki.platform.primary", false)) {
            if (external != null) { external.release(); external = null; }
            if (pixels != null) { pixels.close(); pixels = null; }
        }
        super.onDestroy();
    }
    @Override public void startActivityForResult(Intent intent, int requestCode) {
        String action = intent.getAction();
        if (Intent.ACTION_OPEN_DOCUMENT_TREE.equals(action) || Intent.ACTION_OPEN_DOCUMENT.equals(action)
            || MediaStore.ACTION_PICK_IMAGES.equals(action)) {
            Uri uri = Intent.ACTION_OPEN_DOCUMENT_TREE.equals(action)
                ? DocumentsContract.buildTreeDocumentUri(SmokeDocuments.AUTHORITY, "root")
                : DocumentsContract.buildDocumentUri(SmokeDocuments.AUTHORITY, "root/pal-smoke-photo.png");
            Intent result = new Intent().setData(uri).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            new android.os.Handler(getMainLooper()).post(() -> onActivityResult(requestCode, Activity.RESULT_OK, result));
            return;
        }
        super.startActivityForResult(intent, requestCode);
    }
}
