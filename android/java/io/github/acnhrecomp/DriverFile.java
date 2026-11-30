// An imported GPU driver put in drivers/ (Picker.java), where the game loads the first .so file (custom_driver_file in
// platform_android.cpp: its name ends in a lowercase ".so", sorted by the names' bytes). Nothing of Android is used
// here: tests/DriverFileTest.java runs it on a PC. A phone's shared storage ignores case in names ("A.so" and "a.so" are
// one file there) and the app's own folder does not, so this works on both without asking which one it is.
package io.github.acnhrecomp;

import java.io.File;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.Locale;

final class DriverFile {
    private DriverFile() {}

    // What the file system does, so the test can have one that ignores case.
    interface Disk {
        String[] list(File dir);  // null: it could not be read
        boolean rename(File from, File to);  // over a file already there, in one step
        boolean delete(File f);
    }

    static final Disk DISK = new Disk() {
        @Override public String[] list(File dir) { return dir.list(); }
        @Override public boolean rename(File from, File to) { return from.renameTo(to); }
        @Override public boolean delete(File f) { return f.delete(); }
    };

    // `tmp` (checked, in `dir`) becomes the driver the game loads, named after `wanted`: "ok:<name>" or "error:<why>".
    // The others are removed only once the new one is seen in the folder under a name the game loads. A file whose name
    // differs from the new one's only in case is never removed: it may be the new one.
    static String install(Disk disk, File dir, File tmp, String wanted) {
        String[] there = disk.list(dir);
        if (there == null) {
            disk.delete(tmp);
            return "error:cannot read " + dir;
        }
        String name = pickName(there, wanted);
        if (!disk.rename(tmp, new File(dir, name))) {  // over one of the same name, which is kept when this fails
            disk.delete(tmp);
            return "error:cannot write " + new File(dir, name);
        }
        String[] now = disk.list(dir);
        boolean seen = false;
        if (now != null)
            for (String n : now) seen |= n.equals(name);
        if (!seen) return "error:" + name + " was copied but is not in " + dir + ": the other drivers were kept";
        for (String n : now)
            if (!n.equalsIgnoreCase(name) && n.toLowerCase(Locale.ROOT).endsWith(".so")) disk.delete(new File(dir, n));
        String first = first(disk.list(dir));
        if (!name.equals(first)) return "error:" + name + " was copied, but the game would still load " + first;
        return "ok:" + name;
    }

    // `wanted` ending in a lowercase ".so". When files there differ from it only in case, the one of them the game would
    // load first is replaced. One it cannot load ("X.SO") would keep its name on storage that ignores case: another
    // name is used then.
    static String pickName(String[] there, String wanted) {
        String name = wanted;
        if (name.contains("/") || name.contains("..")) name = "";
        if (name.toLowerCase(Locale.ROOT).endsWith(".so")) name = name.substring(0, name.length() - 3);
        name = (name.isEmpty() ? "driver" : name) + ".so";
        for (;;) {
            String same = null;
            boolean taken = false;
            for (String n : there) {
                if (!n.equalsIgnoreCase(name)) continue;
                if (!loadable(n)) taken = true;
                else if (same == null || compare(n, same) < 0) same = n;
            }
            if (!taken) return same != null ? same : name;
            name = "new-" + name;
        }
    }

    // The driver the game loads, null when there is none.
    static String first(String[] names) {
        String first = null;
        if (names != null)
            for (String n : names)
                if (loadable(n) && (first == null || compare(n, first) < 0)) first = n;
        return first;
    }

    private static boolean loadable(String name) { return name.length() > 3 && name.endsWith(".so"); }

    // As std::string's <: by unsigned bytes.
    private static int compare(String a, String b) {
        byte[] x = a.getBytes(StandardCharsets.UTF_8), y = b.getBytes(StandardCharsets.UTF_8);
        for (int i = 0; i < x.length && i < y.length; i++)
            if (x[i] != y[i]) return (x[i] & 0xff) - (y[i] & 0xff);
        return x.length - y.length;
    }

    // A whole 64-bit ARM shared library: its program headers, the segments they load and its section headers are inside
    // the file. A download cut short is not. A stripped driver passes; one with no section headers at all does too
    // (Android's loader is the one to refuse it).
    static boolean isDriver(File f) {
        try (RandomAccessFile in = new RandomAccessFile(f, "r")) {
            long size = in.length();
            ByteBuffer h = read(in, 0, 64);
            if (h.getInt(0) != 0x464c457f || h.get(4) != 2 || h.get(5) != 1) return false;  // ELF, 64-bit, little-endian
            if (h.getShort(16) != 3 || (h.getShort(18) & 0xffff) != 183) return false;  // a shared library, AArch64
            long ph = h.getLong(32), sh = h.getLong(40);
            int phSize = h.getShort(54) & 0xffff, phCount = h.getShort(56) & 0xffff;
            int shSize = h.getShort(58) & 0xffff, shCount = h.getShort(60) & 0xffff;
            if (phSize != 56 || phCount == 0 || !fits(ph, (long) phSize * phCount, size)) return false;
            if (sh != 0 && shCount != 0 && !fits(sh, (long) shSize * shCount, size)) return false;
            boolean loads = false;
            for (int i = 0; i < phCount; i++) {
                ByteBuffer p = read(in, ph + (long) i * phSize, phSize);
                if (p.getInt(0) != 1) continue;  // PT_LOAD
                if (!fits(p.getLong(8), p.getLong(32), size)) return false;
                loads = true;
            }
            return loads;
        } catch (Exception e) {  // shorter than its header too
            return false;
        }
    }

    private static boolean fits(long at, long length, long size) {
        return at >= 0 && length >= 0 && at <= size && length <= size - at;
    }

    private static ByteBuffer read(RandomAccessFile in, long at, int length) throws java.io.IOException {
        byte[] b = new byte[length];
        in.seek(at);
        in.readFully(b);
        return ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
    }
}
