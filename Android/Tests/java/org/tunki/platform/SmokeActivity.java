package org.tunki.platform;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.MediaStore;

/** Drives the real ContentResolver provider without asking the device owner to select a file. */
public final class SmokeActivity extends PALActivity {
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
