// The import of a GPU driver (android/java DriverFile), on storage that minds case in names and on storage that does
// not. Run by ctest (driver_file) where there is a JDK: java -cp <classes> io.github.acnhrecomp.DriverFileTest <folder>
package io.github.acnhrecomp;

import java.io.File;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

public class DriverFileTest {
    private static int failed;

    private static void check(boolean ok, String what) {
        if (ok) return;
        failed++;
        System.err.println("FAILED: " + what);
    }

    // A folder in memory. Without `cased`, "A.so" and "a.so" are one file, and a rename over it keeps the name it had.
    private static class Memory implements DriverFile.Disk {
        final boolean cased;
        final List<String[]> files = new ArrayList<>();  // name, content
        boolean renames = true, deletes = true, hides;

        Memory(boolean cased, String... names) {
            this.cased = cased;
            for (String n : names) files.add(new String[] {n, "old " + n});
            files.add(new String[] {"import.tmp", "new"});
        }

        String[] find(String name) {
            for (String[] f : files)
                if (cased ? f[0].equals(name) : f[0].equalsIgnoreCase(name)) return f;
            return null;
        }

        @Override public String[] list(File dir) {
            List<String> names = new ArrayList<>();
            for (String[] f : files)
                if (!(hides && f[1].equals("new"))) names.add(f[0]);
            return names.toArray(new String[0]);
        }

        @Override public boolean rename(File from, File to) {
            if (!renames) return false;
            String[] f = find(from.getName()), over = find(to.getName());
            files.remove(f);
            if (over != null) over[1] = f[1];
            else files.add(new String[] {to.getName(), f[1]});
            return true;
        }

        @Override public boolean delete(File f) {
            if (!deletes) return false;
            String[] at = find(f.getName());
            return at != null && files.remove(at);
        }

        String install(String wanted) { return DriverFile.install(this, new File("d"), new File("d", "import.tmp"), wanted); }

        String loaded() {
            String first = DriverFile.first(list(null));
            return first == null ? null : find(first)[1];
        }
    }

    private static byte[] elf() {
        ByteBuffer b = ByteBuffer.allocate(512).order(ByteOrder.LITTLE_ENDIAN);
        b.putInt(0, 0x464c457f).put(4, (byte) 2).put(5, (byte) 1).putShort(16, (short) 3).putShort(18, (short) 183);
        b.putLong(32, 64).putShort(54, (short) 56).putShort(56, (short) 1);  // one program header
        b.putLong(40, 384).putShort(58, (short) 64).putShort(60, (short) 2);  // two section headers, to the end
        b.putInt(64, 1).putLong(72, 0).putLong(96, 384);  // PT_LOAD: 384 bytes from 0
        return b.array();
    }

    private static boolean isDriver(File dir, byte[] data, int length) throws Exception {
        File f = new File(dir, "elf.tmp");
        try (RandomAccessFile o = new RandomAccessFile(f, "rw")) {
            o.setLength(0);
            o.write(data, 0, length);
        }
        boolean is = DriverFile.isDriver(f);
        f.delete();
        return is;
    }

    public static void main(String[] args) throws Exception {
        for (boolean cased : new boolean[] {true, false}) {
            String on = cased ? " (case minded)" : " (case ignored)";
            String[][] cases = {
                // wanted, then what is there
                {"b.so"}, {"b.so", "a.so"}, {"b.so", "b.so"}, {"Vulkan.so", "vulkan.so"}, {"vulkan.so", "Vulkan.so"},
                {"B.SO", "b.so"}, {"b.so", "B.SO"}, {"b.so", "B.SO", "new-b.SO", "a.so"}, {"libvulkan.so.1", "z.so"},
                {"", "driver.so"}, {".so", "a.so"}, {"../x.so", "a.so"}, {"é.so", "É.so", "z.so"},
            };
            for (String[] c : cases) {
                String[] there = java.util.Arrays.copyOfRange(c, 1, c.length);
                Memory m = new Memory(cased, there);
                String what = "'" + c[0] + "' over " + java.util.Arrays.toString(there) + on;
                String r = m.install(c[0]);
                check(r.startsWith("ok:") && r.endsWith(".so"), what + ": " + r);
                check("new".equals(m.loaded()), what + ": loads " + m.loaded());
            }
            // Both cases there, which only one of the two kinds of storage can have.
            if (cased) {
                Memory m = new Memory(true, "A.so", "a.so", "0.so");
                check(m.install("a.so").equals("ok:A.so") && "new".equals(m.loaded()), "both A.so and a.so");
            }
            Memory m = new Memory(cased, "a.so");
            m.renames = false;
            check(m.install("b.so").startsWith("error:") && "old a.so".equals(m.loaded()), "no rename" + on);
            m = new Memory(cased, "a.so");
            m.hides = true;
            check(m.install("b.so").startsWith("error:") && "old a.so".equals(m.loaded()), "not seen after" + on);
            m = new Memory(cased, "a.so");
            m.deletes = false;
            check(m.install("b.so").startsWith("error:") && "old a.so".equals(m.loaded()), "no delete" + on);
        }

        File dir = Files.createTempDirectory(new File(args[0]).toPath(), "driver").toFile();
        // The real file system, whichever kind it is.
        Files.write(new File(dir, "Vulkan.so").toPath(), "old".getBytes());
        File tmp = new File(dir, "import.tmp");
        Files.write(tmp.toPath(), "new".getBytes());
        check(DriverFile.install(DriverFile.DISK, dir, tmp, "vulkan.SO").equals("ok:Vulkan.so"), "on this disk");
        check(new String(Files.readAllBytes(new File(dir, "Vulkan.so").toPath())).equals("new"), "its content");
        new File(dir, "Vulkan.so").delete();

        byte[] whole = elf();
        check(isDriver(dir, whole, 512), "a whole driver");
        for (int n = 0; n < 512; n++) check(!isDriver(dir, whole, n), "cut at " + n);
        byte[] bare = elf();
        ByteBuffer.wrap(bare).order(ByteOrder.LITTLE_ENDIAN).putLong(40, 0).putShort(60, (short) 0);
        check(isDriver(dir, bare, 384), "no section headers");
        check(!isDriver(dir, bare, 383), "no section headers, cut");
        byte[] far = elf();
        ByteBuffer.wrap(far).order(ByteOrder.LITTLE_ENDIAN).putLong(96, Long.MAX_VALUE);
        check(!isDriver(dir, far, 512), "a segment past the end");
        byte[] x86 = elf();
        x86[18] = 62;
        check(!isDriver(dir, x86, 512), "another CPU's");
        dir.delete();
        System.out.println(failed == 0 ? "driver_file: ok" : "driver_file: " + failed + " failed");
        if (failed != 0) System.exit(1);
    }
}
