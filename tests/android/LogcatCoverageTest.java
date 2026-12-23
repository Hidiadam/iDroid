// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.panel;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.FilterInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.Random;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

public class LogcatCoverageTest {
    private static byte[] entry(ZipInputStream in, String name) throws IOException {
        if (!name.equals(in.getNextEntry().getName())) throw new AssertionError(name);
        ByteArrayOutputStream data = new ByteArrayOutputStream();
        byte[] buf = new byte[8192];
        for (int n; (n = in.read(buf)) != -1;) data.write(buf, 0, n);
        return data.toByteArray();
    }

    private static void check(byte[] raw, int limit, boolean fail, String range) throws IOException {
        ByteArrayOutputStream zip = new ByteArrayOutputStream();
        try (ZipOutputStream out = new ZipOutputStream(zip)) {
            out.putNextEntry(new ZipEntry("before"));
            out.write(1);
            out.closeEntry();
            LogShare.writeLogcat(out, new FilterInputStream(new ByteArrayInputStream(raw)) {
                @Override public int read(byte[] b, int off, int len) throws IOException {
                    int n = super.read(b, off, len);
                    if (fail && n == -1) throw new IOException("pipe interrupted");
                    return n;
                }
            }, limit);
            out.putNextEntry(new ZipEntry("after"));
            out.write(2);
            out.closeEntry();
        }
        try (ZipInputStream in = new ZipInputStream(new ByteArrayInputStream(zip.toByteArray()))) {
            int omitted = Math.max(0, raw.length - limit);
            if (entry(in, "before")[0] != 1) throw new AssertionError();
            if (!Arrays.equals(entry(in, "logcat.txt"), Arrays.copyOfRange(raw, omitted, raw.length)))
                throw new AssertionError("raw tail changed");
            String info = new String(entry(in, "logcat-coverage.txt"), StandardCharsets.UTF_8);
            if (!info.contains("Bytes omitted by iDroid: " + omitted + "\n")
                    || !info.contains("Read completed: " + !fail + "\n")
                    || !info.contains("local): " + range + "\n")) throw new AssertionError(info);
            if (entry(in, "after")[0] != 2 || in.getNextEntry() != null) throw new AssertionError();
        }
    }

    public static void main(String[] args) throws Exception {
        String a = "01-01 09:00:00.001", b = "01-01 09:01:00.002";
        String lines = a + " first\n" + b + " last\n";
        byte[] raw = lines.getBytes(StandardCharsets.UTF_8);
        check(new byte[0], 32, false, "unavailable");
        check(raw, raw.length, false, a + " to " + b);
        check(raw, 128, true, a + " to " + b);
        check(raw, raw.length - 1, false, b + " to " + b);
        check(("prefix\n" + lines).getBytes(StandardCharsets.UTF_8), raw.length, false, a + " to " + b);
        check(("prefix" + lines).getBytes(StandardCharsets.UTF_8), raw.length, false, b + " to " + b);
        check(Arrays.copyOf(raw, raw.length - 1), 128, false, a + " to " + a);
        byte[] noise = new byte[5 * 1024 * 1024 + 17];
        new Random(4223).nextBytes(noise);
        for (int limit : new int[]{1, 257, 65536, 4 << 20}) check(noise, limit, false, "unavailable");
        System.out.println("LogcatCoverage OK");
    }
}
