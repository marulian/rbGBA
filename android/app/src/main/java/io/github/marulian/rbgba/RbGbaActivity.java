package io.github.marulian.rbgba;

import android.app.Activity;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.provider.OpenableColumns;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;

public class RbGbaActivity extends SDLActivity {
    private static final int REQUEST_OPEN_DOCUMENT = 1001;
    private int pendingKind = 0;

    public static native void nativeOnFilePicked(String path);
    public static native void nativeOnFilePickCancelled();

    @Override
    protected String[] getLibraries() {
        return new String[] {
            "SDL2",
            "main"
        };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
    }

    public void openDocumentPicker(final int kind) {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                pendingKind = kind;
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType("*/*");
                try {
                    startActivityForResult(intent, REQUEST_OPEN_DOCUMENT);
                } catch (Exception e) {
                    nativeOnFilePickCancelled();
                }
            }
        });
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQUEST_OPEN_DOCUMENT) {
            return;
        }
        if (resultCode != Activity.RESULT_OK || data == null || data.getData() == null) {
            nativeOnFilePickCancelled();
            return;
        }

        final Uri uri = data.getData();
        final int kind = pendingKind;
        new Thread(new Runnable() {
            @Override
            public void run() {
                String copiedPath = copyUriToAppStorage(uri, kind);
                if (copiedPath != null) {
                    nativeOnFilePicked(copiedPath);
                } else {
                    nativeOnFilePickCancelled();
                }
            }
        }).start();
    }

    private String copyUriToAppStorage(Uri uri, int kind) {
        String displayName = queryDisplayName(uri);
        if (displayName == null || displayName.trim().isEmpty()) {
            displayName = (kind == 2) ? "bios.bin" : "game.gba";
        }
        displayName = displayName.replaceAll("[/\\\\:*?\"<>|]", "_");

        File baseDir = getExternalFilesDir(null);
        if (baseDir == null) {
            baseDir = getFilesDir();
        }
        File subDir = new File(baseDir, (kind == 2) ? "bios" : "roms");
        if (!subDir.exists() && !subDir.mkdirs()) {
            return null;
        }
        File outFile = new File(subDir, displayName);

        try (InputStream in = getContentResolver().openInputStream(uri);
             OutputStream out = new FileOutputStream(outFile)) {
            if (in == null) {
                return null;
            }
            byte[] buf = new byte[65536];
            int n;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
            }
            out.flush();
            return outFile.getAbsolutePath();
        } catch (Exception e) {
            return null;
        }
    }

    private String queryDisplayName(Uri uri) {
        try (Cursor cursor = getContentResolver().query(uri, new String[] { OpenableColumns.DISPLAY_NAME }, null, null, null)) {
            if (cursor != null && cursor.moveToFirst()) {
                int idx = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                if (idx >= 0) {
                    return cursor.getString(idx);
                }
            }
        } catch (Exception ignored) {
        }
        return null;
    }
}
