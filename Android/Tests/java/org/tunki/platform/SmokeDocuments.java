package org.tunki.platform;

import android.database.Cursor;
import android.database.MatrixCursor;
import android.os.CancellationSignal;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.provider.DocumentsProvider;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;

/** Test-owned SAF documents. This provider is included only in the smoke APK. */
public final class SmokeDocuments extends DocumentsProvider {
    public static final String AUTHORITY = "org.tunki.platform.smoke.documents";
    private File root;

    @Override public boolean onCreate() {
        try { root = new File(getContext().getCacheDir(), "pal-smoke-documents").getCanonicalFile(); }
        catch (IOException failure) { return false; }
        if (!root.isDirectory() && !root.mkdirs()) return false;
        File photo = new File(root, "pal-smoke-photo.png");
        try (FileOutputStream stream = new FileOutputStream(photo)) {
            stream.write(android.util.Base64.decode(
                "iVBORw0KGgoAAAANSUhEUgAAAAoAAAAUCAIAAAA7jDsBAAAAFUlEQVR4nGPgSjmBBzGMSo9KU0saAMU48jHExU2mAAAAAElFTkSuQmCC",
                android.util.Base64.DEFAULT));
        } catch (IOException failure) { return false; }
        return true;
    }

    private File file(String id) throws FileNotFoundException {
        try {
            if (id.equals("root")) return root;
            if (!id.startsWith("root/")) throw new FileNotFoundException(id);
            File value = new File(root, id.substring(5)).getCanonicalFile();
            if (!value.getPath().startsWith(root.getCanonicalPath() + File.separator)) throw new FileNotFoundException(id);
            return value;
        } catch (IOException failure) { throw new FileNotFoundException(id); }
    }
    private String id(File file) { return file.equals(root) ? "root" : "root/" + file.getPath().substring(root.getPath().length() + 1); }
    private String mime(File file) {
        if (file.isDirectory()) return DocumentsContract.Document.MIME_TYPE_DIR;
        if (file.getName().endsWith(".png")) return "image/png";
        return "application/octet-stream";
    }
    private static final String[] ROOT_COLUMNS = {
        DocumentsContract.Root.COLUMN_ROOT_ID, DocumentsContract.Root.COLUMN_DOCUMENT_ID,
        DocumentsContract.Root.COLUMN_TITLE, DocumentsContract.Root.COLUMN_FLAGS
    };
    private static final String[] DOCUMENT_COLUMNS = {
        DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
        DocumentsContract.Document.COLUMN_MIME_TYPE, DocumentsContract.Document.COLUMN_SIZE,
        DocumentsContract.Document.COLUMN_LAST_MODIFIED, DocumentsContract.Document.COLUMN_FLAGS
    };

    @Override public Cursor queryRoots(String[] projection) {
        MatrixCursor cursor = new MatrixCursor(projection == null ? ROOT_COLUMNS : projection);
        MatrixCursor.RowBuilder row = cursor.newRow();
        row.add(DocumentsContract.Root.COLUMN_ROOT_ID, "root");
        row.add(DocumentsContract.Root.COLUMN_DOCUMENT_ID, "root");
        row.add(DocumentsContract.Root.COLUMN_TITLE, "PAL smoke documents");
        row.add(DocumentsContract.Root.COLUMN_FLAGS, DocumentsContract.Root.FLAG_SUPPORTS_CREATE | DocumentsContract.Root.FLAG_SUPPORTS_IS_CHILD);
        return cursor;
    }
    private void add(MatrixCursor cursor, File file) {
        MatrixCursor.RowBuilder row = cursor.newRow();
        row.add(DocumentsContract.Document.COLUMN_DOCUMENT_ID, id(file));
        row.add(DocumentsContract.Document.COLUMN_DISPLAY_NAME, file.getName());
        row.add(DocumentsContract.Document.COLUMN_MIME_TYPE, mime(file));
        row.add(DocumentsContract.Document.COLUMN_SIZE, file.length());
        row.add(DocumentsContract.Document.COLUMN_LAST_MODIFIED, file.lastModified());
        int flags = DocumentsContract.Document.FLAG_SUPPORTS_WRITE | DocumentsContract.Document.FLAG_SUPPORTS_DELETE |
                    DocumentsContract.Document.FLAG_SUPPORTS_RENAME;
        if (file.isDirectory()) flags |= DocumentsContract.Document.FLAG_DIR_SUPPORTS_CREATE;
        row.add(DocumentsContract.Document.COLUMN_FLAGS, flags);
    }
    @Override public Cursor queryDocument(String documentId, String[] projection) throws FileNotFoundException {
        MatrixCursor cursor = new MatrixCursor(projection == null ? DOCUMENT_COLUMNS : projection);
        File file = file(documentId);
        if (file.exists()) add(cursor, file);
        return cursor;
    }
    @Override public Cursor queryChildDocuments(String parent, String[] projection, String sort) throws FileNotFoundException {
        MatrixCursor cursor = new MatrixCursor(projection == null ? DOCUMENT_COLUMNS : projection);
        File[] children = file(parent).listFiles();
        if (children != null) for (File child : children) add(cursor, child);
        return cursor;
    }
    @Override public boolean isChildDocument(String parent, String child) {
        try { return file(child).getPath().startsWith(file(parent).getPath() + File.separator); }
        catch (FileNotFoundException failure) { return false; }
    }
    @Override public ParcelFileDescriptor openDocument(String documentId, String mode, CancellationSignal cancellation)
        throws FileNotFoundException { return ParcelFileDescriptor.open(file(documentId), ParcelFileDescriptor.parseMode(mode)); }
    @Override public String getDocumentType(String documentId) throws FileNotFoundException { return mime(file(documentId)); }
    @Override public String createDocument(String parent, String mime, String name) throws FileNotFoundException {
        if (name.isEmpty() || name.contains("/") || name.equals(".") || name.equals("..")) throw new FileNotFoundException(name);
        File target = new File(file(parent), name);
        try {
            if (DocumentsContract.Document.MIME_TYPE_DIR.equals(mime) ? !target.mkdir() : !target.createNewFile())
                throw new FileNotFoundException(name);
            return id(target);
        } catch (IOException failure) { throw new FileNotFoundException(name); }
    }
    @Override public void deleteDocument(String documentId) throws FileNotFoundException {
        File target = file(documentId);
        if (target.equals(root) || !target.delete()) throw new FileNotFoundException(documentId);
    }
    @Override public String renameDocument(String documentId, String name) throws FileNotFoundException {
        if (name.contains("/") || name.equals(".") || name.equals("..")) throw new FileNotFoundException(name);
        File source = file(documentId), target = new File(source.getParentFile(), name);
        if (source.equals(root) || target.exists() || !source.renameTo(target)) throw new FileNotFoundException(name);
        return id(target);
    }
}
