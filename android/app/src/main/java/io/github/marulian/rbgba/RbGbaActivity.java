package io.github.marulian.rbgba;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.res.AssetManager;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicLong;

public class RbGbaActivity extends SDLActivity {
    private static final int REQUEST_OPEN_DOCUMENT = 1001;
    private static final int REQUEST_CREATE_DOCUMENT = 1002;
    private static final int REQUEST_OPEN_DOCUMENT_TREE = 1003;
    private int pendingKind = 0;
    private final ConcurrentHashMap<String, Uri> pendingExportUris = new ConcurrentHashMap<>();
    private final AtomicLong exportCounter = new AtomicLong(0);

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
        extractBundledShaders();
        super.onCreate(savedInstanceState);
    }

    private void extractBundledShaders() {
        try {
            File targetDir = new File(getFilesDir(), "shaders");
            File stampFile = new File(targetDir, ".rbgba-shaders-version");
            String versionStamp = "dev";
            try {
                PackageInfo pi = getPackageManager().getPackageInfo(getPackageName(), 0);
                @SuppressWarnings("deprecation")
                long versionCode = (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P)
                        ? pi.getLongVersionCode()
                        : (long) pi.versionCode;
                versionStamp = pi.versionName + ":" + versionCode;
            } catch (Exception ignored) {
            }
            if (targetDir.exists() && stampFile.exists()) {
                try (FileInputStream fis = new FileInputStream(stampFile)) {
                    byte[] data = new byte[128];
                    int n = fis.read(data);
                    if (n > 0 && versionStamp.equals(new String(data, 0, n, StandardCharsets.UTF_8))) {
                        return;
                    }
                } catch (Exception ignored) {
                }
            }
            copyAssetTree(getAssets(), "shaders", targetDir);
            if (!targetDir.exists()) {
                targetDir.mkdirs();
            }
            try (FileOutputStream fos = new FileOutputStream(stampFile)) {
                fos.write(versionStamp.getBytes(StandardCharsets.UTF_8));
            } catch (Exception ignored) {
            }
        } catch (Exception ignored) {
        }
    }

    private static void copyAssetTree(AssetManager assets, String assetPath, File dst) throws IOException {
        String[] children = assets.list(assetPath);
        if (children != null && children.length > 0) {
            if (!dst.exists() && !dst.mkdirs()) {
                return;
            }
            for (String child : children) {
                copyAssetTree(assets, assetPath + "/" + child, new File(dst, child));
            }
            return;
        }
        File parent = dst.getParentFile();
        if (parent != null && !parent.exists()) {
            parent.mkdirs();
        }
        try (InputStream in = assets.open(assetPath);
             OutputStream out = new FileOutputStream(dst)) {
            byte[] buf = new byte[16384];
            int n;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
            }
        }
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

    public void openCreateDocumentPicker(final int kind, final String suggestedName, final String mimeType) {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                pendingKind = kind;
                Intent intent = new Intent(Intent.ACTION_CREATE_DOCUMENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType((mimeType != null && !mimeType.isEmpty()) ? mimeType : "application/octet-stream");
                if (suggestedName != null && !suggestedName.isEmpty()) {
                    intent.putExtra(Intent.EXTRA_TITLE, suggestedName);
                }
                try {
                    startActivityForResult(intent, REQUEST_CREATE_DOCUMENT);
                } catch (Exception e) {
                    nativeOnFilePickCancelled();
                }
            }
        });
    }

    public void openDocumentTreePicker() {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
                intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION
                        | Intent.FLAG_GRANT_WRITE_URI_PERMISSION
                        | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
                try {
                    startActivityForResult(intent, REQUEST_OPEN_DOCUMENT_TREE);
                } catch (Exception e) {
                    nativeOnFilePickCancelled();
                }
            }
        });
    }

    public void commitExportedFile(final String stagingPath) {
        if (stagingPath == null) {
            return;
        }
        final Uri uri = pendingExportUris.remove(stagingPath);
        if (uri == null) {
            return;
        }
        new Thread(new Runnable() {
            @Override
            public void run() {
                File src = new File(stagingPath);
                if (!src.exists()) {
                    return;
                }
                try (InputStream in = new FileInputStream(src);
                     OutputStream out = getContentResolver().openOutputStream(uri, "wt")) {
                    if (out == null) {
                        return;
                    }
                    byte[] buf = new byte[65536];
                    int n;
                    while ((n = in.read(buf)) > 0) {
                        out.write(buf, 0, n);
                    }
                    out.flush();
                } catch (Exception ignored) {
                } finally {
                    src.delete();
                }
            }
        }).start();
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQUEST_OPEN_DOCUMENT
                && requestCode != REQUEST_CREATE_DOCUMENT
                && requestCode != REQUEST_OPEN_DOCUMENT_TREE) {
            return;
        }
        if (resultCode != Activity.RESULT_OK || data == null || data.getData() == null) {
            nativeOnFilePickCancelled();
            return;
        }

        final Uri uri = data.getData();
        final int kind = pendingKind;
        if (requestCode == REQUEST_CREATE_DOCUMENT) {
            String stagingPath = createStagingExportPath(uri, kind);
            if (stagingPath != null) {
                pendingExportUris.put(stagingPath, uri);
                nativeOnFilePicked(stagingPath);
            } else {
                nativeOnFilePickCancelled();
            }
            return;
        }
        if (requestCode == REQUEST_OPEN_DOCUMENT_TREE) {
            final int flags = data.getFlags() & (Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            try {
                getContentResolver().takePersistableUriPermission(uri, flags);
            } catch (Exception ignored) {
            }
            String folderPath = resolveTreeFolderPath(uri);
            if (folderPath != null) {
                nativeOnFilePicked(folderPath);
            } else {
                nativeOnFilePickCancelled();
            }
            return;
        }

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

    private static String subDirForKind(int kind) {
        switch (kind) {
            case 2: return "bios";
            case 3: return "states";
            case 4: return "patches";
            case 5: return "cheats";
            case 6: return "saves";
            case 7: return "screenshots";
            case 9: return "saves";
            case 10: return "shaders";
            default: return "roms";
        }
    }

    private static String defaultNameForKind(int kind) {
        switch (kind) {
            case 2: return "bios.bin";
            case 3: return "state.ss0";
            case 4: return "patch.ips";
            case 5: return "cheats.cheats";
            case 6: return "save.sav";
            case 7: return "screenshot.png";
            case 8: return "file.bin";
            case 9: return "save.sps";
            case 10: return "custom.shader";
            default: return "game.gba";
        }
    }

    private String createStagingExportPath(Uri uri, int kind) {
        String displayName = queryDisplayName(uri);
        if (displayName == null || displayName.trim().isEmpty()) {
            displayName = defaultNameForKind(kind);
        }
        displayName = displayName.trim().replaceAll("[/\\\\:*?\"<>|]", "_");
        if (displayName.equals(".") || displayName.equals("..")) {
            displayName = defaultNameForKind(kind);
        }
        File baseDir = getExternalFilesDir(null);
        if (baseDir == null) {
            baseDir = getFilesDir();
        }
        File exportDir = new File(baseDir, "exports");
        if (!exportDir.exists() && !exportDir.mkdirs()) {
            return null;
        }
        String uniqueName = System.nanoTime() + "_" + exportCounter.incrementAndGet() + "_" + displayName;
        File outFile = new File(exportDir, uniqueName);
        return outFile.getAbsolutePath();
    }

    private String resolveTreeFolderPath(Uri treeUri) {
        try {
            String docId = DocumentsContract.getTreeDocumentId(treeUri);
            if (docId != null && docId.startsWith("primary:")) {
                String rel = docId.substring("primary:".length());
                File ext = Environment.getExternalStorageDirectory();
                File candidate = rel.isEmpty() ? ext : new File(ext, rel);
                if (candidate.exists() && candidate.isDirectory() && candidate.canWrite()) {
                    return candidate.getAbsolutePath();
                }
            }
            String sanitized = (docId != null ? docId : "folder").replaceAll("[^a-zA-Z0-9._-]", "_");
            File baseDir = getExternalFilesDir(null);
            if (baseDir == null) {
                baseDir = getFilesDir();
            }
            File fallback = new File(new File(baseDir, "folders"), sanitized);
            if (fallback.exists() || fallback.mkdirs()) {
                return fallback.getAbsolutePath();
            }
        } catch (Exception ignored) {
        }
        return null;
    }

    private String copyUriToAppStorage(Uri uri, int kind) {
        String displayName = queryDisplayName(uri);
        if (displayName == null || displayName.trim().isEmpty()) {
            displayName = defaultNameForKind(kind);
        }
        displayName = displayName.replaceAll("[/\\\\:*?\"<>|]", "_");

        File baseDir = getExternalFilesDir(null);
        if (baseDir == null) {
            baseDir = getFilesDir();
        }
        File subDir = new File(baseDir, subDirForKind(kind));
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
