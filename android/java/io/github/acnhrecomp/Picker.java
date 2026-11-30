// The settings screen's folder picker and "open folder" while the game runs (the Saves page: import, export, the
// save folder). NativeActivity cannot get an activity result, so platform_android.cpp starts this one: with "out" it
// asks for a folder (the system picker) and writes its path to that file ("" when cancelled), which pick_result()
// reads; with "open" it shows that folder in a file manager; with "driver" (a game folder's drivers/) and "out" it asks
// for a GPU driver, a .so or the .zip emulators' drivers come in, and copies its .so there ("ok:<name>",
// "error:<why>", or "" when cancelled); with "file" (a folder) and "out" it asks for a file (the Amiibo .bin) and copies
// it into that folder, the game opening a path and not the picker's content:// address (its path, "error:<why>", or "").
package io.github.acnhrecomp;

import android.app.Activity;
import android.content.Intent;
import android.database.Cursor;
import android.provider.OpenableColumns;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.DocumentsContract;
import android.widget.Toast;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.nio.charset.StandardCharsets;

public class Picker extends Activity {
    private static final int PICK = 1, PICK_DRIVER = 2, PICK_FILE = 3;
    private static final long MAX_DRIVER = 256L << 20;  // a Turnip build is ~20 MB
    private static final long MAX_FILE = 1L << 20;      // an Amiibo dump is 540 bytes
    // A picked file's copy, on a thread of its own. It goes on when Android re-creates the activity (a language or font
    // size change): the instance on the screen when it ends is the one to close, not the one that started it.
    private static final class Copy {
        Picker shown;  // main thread only
        boolean answered;  // under its lock: the first answer is the only one
    }
    private static final Map<String, Copy> COPIES = new HashMap<>();  // by answer file; main thread only

    private String out;
    private boolean copying;  // this request's copy was started, by this instance or the one before it
    private boolean answered;  // by this instance, without a copy

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        String open = getIntent().getStringExtra("open");
        if (open != null) {
            openFolder(open);
            finish();
            return;
        }
        out = getIntent().getStringExtra("out");
        if (state != null) {  // re-created
            copying = state.getBoolean("copying");
            Copy copy = COPIES.get(out);
            if (copy != null) copy.shown = this;
            else if (copying) finish();  // it ended meanwhile, or with its process: nothing else would close this
            return;  // no copy yet: the picker is up, and its result still comes here
        }
        if (getIntent().getStringExtra("file") != null) {
            // Any type: the .bin has no MIME type of its own, and a filter on application/octet-stream hides it in some
            // phones' pickers and providers.
            try {
                Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                i.addCategory(Intent.CATEGORY_OPENABLE);
                i.setType("*/*");
                startActivityForResult(i, PICK_FILE);
            } catch (Exception e) {
                answer("error:" + e);
            }
            return;
        }
        if (getIntent().getStringExtra("driver") != null) {
            try {
                Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                i.addCategory(Intent.CATEGORY_OPENABLE);
                i.setType("*/*");
                startActivityForResult(i, PICK_DRIVER);
            } catch (Exception e) {
                answer("error:" + e);
            }
            return;
        }
        try {
            startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), PICK);
        } catch (Exception e) {
            answer("");
        }
    }

    @Override
    protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putBoolean("copying", copying);
    }

    // Closed for good without an answer, e.g. by the app's icon opened again while the picker was up: cancelled, so the
    // game does not wait for ever. Back while an Amiibo is copied cancels it; a driver's copy goes on and answers.
    @Override
    protected void onDestroy() {
        super.onDestroy();
        Copy copy = COPIES.get(out);
        if (copy != null && copy.shown == this) copy.shown = null;
        if (!isFinishing() || out == null || answered) return;
        if (copy == null) {
            if (!copying) write(out, "");
        } else if (getIntent().getStringExtra("file") != null) {
            synchronized (copy) {
                if (!copy.answered) write(out, "");
                copy.answered = true;
            }
        }
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == PICK_DRIVER || request == PICK_FILE) {
            if (result != RESULT_OK || data == null || data.getData() == null) {
                answer("");
                return;
            }
            final Uri uri = data.getData();
            final Copy copy = new Copy();
            copy.shown = this;
            copying = true;
            COPIES.put(out, copy);
            new Thread(() -> {  // a copy (from a cloud provider, a download) off the main thread
                String text;
                try {
                    text = request == PICK_DRIVER ? importDriver(uri) : importFile(uri);
                } catch (RuntimeException e) {  // a provider's, e.g. its access taken back
                    text = "error:" + e;
                }
                synchronized (copy) {
                    if (!copy.answered) write(out, text);
                    copy.answered = true;
                }
                new Handler(Looper.getMainLooper()).post(() -> {
                    COPIES.remove(out);
                    if (copy.shown != null) copy.shown.finish();
                });
            }).start();
            return;
        }
        String path = "";
        if (request == PICK && result == RESULT_OK && data != null && data.getData() != null) {
            try {
                path = pathOf(data.getData());
            } catch (Exception e) {
                path = "";
            }
        }
        answer(path);
    }

    private void answer(String text) {
        if (out != null) write(out, text);
        answered = true;
        finish();
    }

    private static void write(String out, String path) {
        File f = new File(out), tmp = new File(out + ".tmp");
        try (FileOutputStream o = new FileOutputStream(tmp)) {
            o.write((path + "\n").getBytes(StandardCharsets.UTF_8));
        } catch (Exception e) {
            return;
        }
        tmp.renameTo(f);  // whole, or not at all: the game polls for it
    }

    // The picked driver into drivers/, alone there (the game loads the first .so in it, platform_android.cpp): a .so as
    // it is, or from a .zip the .so its meta.json names (AdrenoTools' "libraryName"), else its only .so. Written to a
    // temporary file first and renamed into place before the other drivers there are removed, so a failure leaves the
    // old one in use.
    private String importDriver(Uri uri) {
        File dir = new File(getIntent().getStringExtra("driver"));
        if (!dir.isDirectory() && !dir.mkdirs()) return "error:cannot create " + dir;
        String name = displayName(uri, "driver.zip");
        File tmp = new File(dir, "import.tmp");
        String outName;
        try {
            if (name.toLowerCase(Locale.ROOT).endsWith(".so")) {
                try (InputStream in = getContentResolver().openInputStream(uri)) {
                    if (in == null) return "error:cannot read " + name;
                    copy(in, tmp, MAX_DRIVER);
                }
                outName = name;
            } else {
                outName = zipDriverName(uri);
                if (outName.startsWith("error:")) return outName;
                boolean found = false;
                try (InputStream in = getContentResolver().openInputStream(uri);
                     ZipInputStream z = new ZipInputStream(in)) {
                    for (ZipEntry e; (e = z.getNextEntry()) != null;) {
                        if (!e.isDirectory() && baseName(e.getName()).equals(outName)) {
                            copy(z, tmp, MAX_DRIVER);
                            found = true;
                            break;
                        }
                    }
                }
                if (!found) return "error:" + outName + " not found in " + name;
            }
        } catch (Exception e) {
            tmp.delete();
            return "error:" + e.getMessage();
        }
        if (outName.isEmpty() || outName.contains("/") || outName.contains("..")) outName = "driver.so";
        File dst = new File(dir, outName);
        if (dst.exists() && !dst.delete()) {
            tmp.delete();
            return "error:cannot replace " + dst;
        }
        if (!tmp.renameTo(dst)) {
            tmp.delete();
            return "error:cannot write " + dst;
        }
        File[] old = dir.listFiles();
        if (old != null)
            for (File f : old)
                if (!f.equals(dst) && f.getName().toLowerCase(Locale.ROOT).endsWith(".so")) f.delete();
        return "ok:" + outName;
    }
    // The picked file into the "file" folder (the game folder's amiibo/), else the app's own files/amiibo when that one
    // cannot be written: its path, or "error:<why>". A copy, as the picker's address is content://, which the game's
    // fopen cannot open, and the file may be in a cloud provider or another app's folder.
    private String importFile(Uri uri) {
        String name = displayName(uri, "amiibo.bin");
        if (name.isEmpty() || name.startsWith(".") || name.contains("/")) name = "amiibo.bin";
        String why = "";
        for (File dir : new File[] {new File(getIntent().getStringExtra("file")), new File(getFilesDir(), "amiibo")}) {
            if (!dir.isDirectory() && !dir.mkdirs()) {
                why = "cannot create " + dir;
                continue;
            }
            File tmp = new File(dir, "import.tmp"), dst = new File(dir, name);
            try (InputStream in = getContentResolver().openInputStream(uri)) {
                if (in == null) return "error:cannot read " + name;
                copy(in, tmp, MAX_FILE);
            } catch (Exception e) {
                tmp.delete();
                why = e.getMessage() != null ? e.getMessage() : e.toString();
                continue;
            }
            if ((dst.exists() && !dst.delete()) || !tmp.renameTo(dst)) {
                tmp.delete();
                why = "cannot write " + dst;
                continue;
            }
            return dst.getAbsolutePath();
        }
        return "error:" + why;
    }
    // A driver .zip's .so: the one its meta.json names, else the only one there.
    private String zipDriverName(Uri uri) throws Exception {
        String named = null, only = null;
        int count = 0;
        try (InputStream in = getContentResolver().openInputStream(uri); ZipInputStream z = new ZipInputStream(in)) {
            for (ZipEntry e; (e = z.getNextEntry()) != null;) {
                if (e.isDirectory()) continue;
                String base = baseName(e.getName());
                if (base.equalsIgnoreCase("meta.json")) {
                    java.io.ByteArrayOutputStream b = new java.io.ByteArrayOutputStream();
                    byte[] buf = new byte[8192];
                    for (int n; (n = z.read(buf)) > 0 && b.size() < 65536;) b.write(buf, 0, n);
                    java.util.regex.Matcher m = java.util.regex.Pattern
                        .compile("\"libraryName\"\\s*:\\s*\"([^\"]+)\"").matcher(b.toString("UTF-8"));
                    if (m.find()) named = baseName(m.group(1));
                } else if (base.toLowerCase(Locale.ROOT).endsWith(".so")) {
                    only = base;
                    count++;
                }
            }
        }
        if (named != null) return named;
        if (count == 1) return only;
        return count == 0 ? "error:no .so file in the .zip" : "error:the .zip holds several drivers: pick its .so";
    }
    private static String baseName(String path) { return path.substring(path.lastIndexOf('/') + 1); }
    private String displayName(Uri uri, String unknown) {
        try (Cursor c = getContentResolver().query(uri, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst() && c.getString(0) != null) {
                String n = c.getString(0);
                return n.substring(n.lastIndexOf('/') + 1);
            }
        } catch (Exception e) {
            // the name stays unknown (a driver: treated as a .zip)
        }
        return unknown;
    }
    private static void copy(InputStream in, File to, long max) throws Exception {
        byte[] buf = new byte[1 << 16];
        long total = 0;
        try (OutputStream o = new FileOutputStream(to)) {
            for (int n; (n = in.read(buf)) > 0;) {
                total += n;
                if (total > max)
                    throw new Exception(max == MAX_DRIVER ? "the file is larger than a driver" : "the file is larger than expected");
                o.write(buf, 0, n);
            }
        }
    }
    // As Home.pathOf: "primary:Games/ACNH" is the phone's storage, "7EFF-EC74:ACNH" a memory card.
    static String pathOf(Uri tree) {
        String id = DocumentsContract.getTreeDocumentId(tree);
        int colon = id.indexOf(':');
        String volume = colon < 0 ? id : id.substring(0, colon), rest = colon < 0 ? "" : id.substring(colon + 1);
        String base = volume.equals("primary") ? Environment.getExternalStorageDirectory().getAbsolutePath()
                                               : "/storage/" + volume;
        return rest.isEmpty() ? base : base + "/" + rest;
    }

    // The folder in the system's file manager (DocumentsUI), when the path is on shared storage; else (the app's own
    // folder, which no other app may open) its path in a toast.
    private void openFolder(String path) {
        String root = Environment.getExternalStorageDirectory().getAbsolutePath();
        String id = null;
        if (path.equals(root)) id = "primary:";
        else if (path.startsWith(root + "/")) id = "primary:" + path.substring(root.length() + 1);
        else if (path.startsWith("/storage/")) {
            String rest = path.substring("/storage/".length());
            int slash = rest.indexOf('/');
            id = slash < 0 ? rest + ":" : rest.substring(0, slash) + ":" + rest.substring(slash + 1);
        }
        if (id != null) {
            Uri uri = DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", id);
            for (String type : new String[] {DocumentsContract.Document.MIME_TYPE_DIR, null}) {
                try {
                    Intent i = new Intent(Intent.ACTION_VIEW);
                    if (type != null) i.setDataAndType(uri, type);
                    else i.setData(uri);
                    i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    startActivity(i);
                    return;
                } catch (Exception e) {
                    // next
                }
            }
        }
        Toast.makeText(getApplicationContext(), path, Toast.LENGTH_LONG).show();
    }
}
