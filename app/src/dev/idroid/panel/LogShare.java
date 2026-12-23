// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.app.Activity;
import android.content.ClipData;
import android.content.Context;
import android.content.Intent;
import android.os.Build;
import android.os.PowerManager;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.nio.file.attribute.FileTime;
import java.text.SimpleDateFormat;
import java.util.Arrays;
import java.util.Date;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * The logs, for a problem's report: one ZIP archive, shared with what the user picks (the
 * settings' "share the logs", SettingsActivity), through LogProvider. In it: this device and
 * app (SettingsActivity.device), what files/ holds, ikernel's log and those of the GPU's host
 * and the firmware's preparation, the debugging files beside them, this app's logcat and iOS's
 * crash reports. A log is its last LOG_TAIL bytes: ikernel's grows for as long as iOS runs.
 */
final class LogShare {
    private static final long LOG_TAIL = 16L << 20, LOGCAT_TAIL = 4L << 20, CRASH_TAIL = 1L << 20;
    private static final int CRASH_REPORTS = 30;
    private static final String[] LOGS = {"ikernel.log", "gpu-host.log", "gpu-probe.log", "fwprep.log", "fwprep-job.log", "fwprep-registry.log"};
    private static final String[] SETTINGS = {"ikernel.args", "ikernel.run", "gpu-host.args"};
    private static final String[] CRASH_DIRS = {
        "root/private/var/mobile/Library/Logs/CrashReporter", "root/private/var/root/Library/Logs/CrashReporter",
    };

    private LogShare() {}

    /** Writes the archive (on a thread of the caller's: it reads megabytes) and returns it. */
    static File collect(Context c) throws IOException {
        return archive(LogProvider.dir(c), out -> {
            Device guest = Device.current(c);
            File home = guest.home(c);
            text(out, "device.txt", "Collected " + new Date() + "\n\n" + SettingsActivity.device(c)
                    + ThermalSnapshot.describe(new File("/sys"), thermalStatus(c)) + "\n"
                    + "- Saved IPv4 default route: " + NetworkSummary.ipv4(new File(home, "network-v4"))
                    + "\n- GPU driver: " + Gpu.driverSummary(c, home)
                    + ExitReport.archiveDetail(c, guest.system)
                    + "\n\n" + listing(home));
            for (String name : LOGS) tail(out, name, new File(home, name), LOG_TAIL);
            for (String name : SETTINGS) tail(out, name, new File(home, name), LOG_TAIL);
            tail(out, PREVIOUS, new File(home, PREVIOUS), PREVIOUS_BYTES);
            logcat(out);
            for (String d : CRASH_DIRS) crashReports(out, new File(home, d));
        });
    }

    private static int thermalStatus(Context c) {
        if (Build.VERSION.SDK_INT >= 29) {
            try {
                PowerManager power = c.getSystemService(PowerManager.class);
                if (power != null) return power.getCurrentThermalStatus();
            } catch (RuntimeException ignored) {
                // Failure of the thermal service must not prevent sharing the logs.
            }
        }
        return -1;
    }

    // A small, editable alternative to an archive. No logcat, crash reports or file listing.
    static String excerpt(Context c) {
        File home = Kernel.home(c);
        StringBuilder text = new StringBuilder(SettingsActivity.device(c));
        appendExcerpt(text, new File(home, "gpu-probe.log"), 8192);
        appendExcerpt(text, new File(home, "ikernel.log"), 24576);
        return text.toString();
    }

    // At most 100 lines per file. Read one extra byte to recognize an exact line boundary.
    static void appendExcerpt(StringBuilder text, File file, int limit) {
        if (!file.isFile()) return;
        try (RandomAccessFile r = new RandomAccessFile(file, "r")) {
            long end = r.length(), start = Math.max(0, end - limit - 1);
            byte[] buf = new byte[(int) (end - start)];
            r.seek(start);
            r.readFully(buf);
            int first = buf.length;
            int lines = 0;
            while (first > 0) {
                if (buf[--first] == '\n' && first < buf.length - 1 && ++lines == 100) {
                    first++;
                    break;
                }
            }
            if (first == 0 && buf.length > limit) {
                while (first < buf.length && buf[first++] != '\n') {}
            }
            if (first < buf.length) {
                text.append("\n--- ").append(file.getName()).append(" ---\n")
                        .append(new String(buf, first, buf.length - first, java.nio.charset.StandardCharsets.UTF_8));
            }
        } catch (IOException ignored) {
            // A missing or truncated log does not prevent sharing the other one.
        }
    }

    interface Contents {
        void write(ZipOutputStream out) throws IOException;
    }

    private static File lastArchive;  // break ties on filesystems with coarse modification times

    // A recipient may still be opening the previous URI. Serialize collectors across
    // activity recreations, never reuse a name and rotate only after a successful close.
    static synchronized File archive(File dir, Contents contents) throws IOException {
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("no " + dir);
        String stamp = new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date());
        File zip = File.createTempFile("idroid-logs-" + stamp + "-", ".zip", dir);
        try (ZipOutputStream out = new ZipOutputStream(new FileOutputStream(zip))) {
            contents.write(out);
        } catch (IOException | RuntimeException e) {
            zip.delete();
            throw e;
        }
        File previous = null;
        File[] files = dir.listFiles();
        if (files != null) for (File f : files) {
            String name = f.getName();
            if (f.equals(zip) || !name.startsWith("idroid-logs-") || !name.endsWith(".zip")) continue;
            if (previous == null || f.equals(lastArchive)
                    || (!previous.equals(lastArchive) && f.lastModified() > previous.lastModified())) {
                if (previous != null) previous.delete();
                previous = f;
            } else {
                f.delete();
            }
        }
        lastArchive = zip;
        return zip;
    }

    static void shareSummary(Activity a, String text) {
        Intent send = new Intent(Intent.ACTION_SEND).setType("text/plain")
                .putExtra(Intent.EXTRA_TEXT, text);
        a.startActivity(Intent.createChooser(send, a.getString(R.string.exit_title)));
    }

    /** The share sheet, for an archive collect made. */
    static void share(Activity a, File zip) {
        android.net.Uri uri = LogProvider.uri(zip);
        Intent send = new Intent(Intent.ACTION_SEND)
                .setType("application/zip")
                .putExtra(Intent.EXTRA_STREAM, uri)
                .putExtra(Intent.EXTRA_SUBJECT, zip.getName())
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        send.setClipData(ClipData.newRawUri(zip.getName(), uri));  // the grant reaches the chooser's pick
        Intent chooser = Intent.createChooser(send, a.getString(R.string.settings_logs));
        // Not to iOS: InstallActivity takes ZIP files too.
        chooser.putExtra(Intent.EXTRA_EXCLUDE_COMPONENTS,
                new android.content.ComponentName[] {new android.content.ComponentName(a, InstallActivity.class)});
        a.startActivity(chooser);
    }

    /**
     * What files/ holds, one level down: which debugging files are there, how big things are,
     * and when each file was last written. A log is not always this boot's: gpu-probe.log is
     * written by the first-run guide alone, so after an update it is still the older version's.
     */
    private static String listing(File home) {
        StringBuilder s = new StringBuilder("files/:\n");
        File[] files = home.listFiles();
        if (files == null) return s.append("  (cannot list)\n").toString();
        Arrays.sort(files);
        SimpleDateFormat time = new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.ROOT);
        for (File f : files)
            s.append("  ").append(f.getName()).append(f.isDirectory() ? "/"
                    : "  " + f.length() + " bytes  " + time.format(new Date(f.lastModified()))).append('\n');
        return s.toString();
    }

    private static void text(ZipOutputStream out, String name, String text) throws IOException {
        out.putNextEntry(new ZipEntry(name));
        out.write(text.getBytes("UTF-8"));
        out.closeEntry();
    }

    // A new boot may already have replaced the path. Date the file we actually opened.
    private static long modified(RandomAccessFile file) {
        try {
            return android.system.Os.fstat(file.getFD()).st_mtime * 1000L;
        } catch (android.system.ErrnoException | IOException ignored) {
            return 0;
        }
    }

    /** A file's last bytes, with a line that says what was left out. */
    static void tail(ZipOutputStream out, String name, File f, long max) throws IOException {
        if (!f.isFile()) return;
        try (RandomAccessFile r = new RandomAccessFile(f, "r")) {
            long len = r.length(), from = Math.max(0, len - max);
            ZipEntry entry = new ZipEntry(name);
            long time = modified(r);
            if (time > 0) entry.setLastModifiedTime(FileTime.fromMillis(time));
            out.putNextEntry(entry);
            if (from > 0) out.write(("[the first " + from + " of " + len + " bytes are left out]\n").getBytes("UTF-8"));
            // A boot can truncate the file and a running guest can keep appending.
            // Stop at EOF or the original end. Include the preceding byte in the scan
            // so a line starting exactly at the limit is kept.
            boolean skip = from > 0;
            long start = skip ? from - 1 : from;
            r.seek(start);
            byte[] buf = new byte[64 << 10];
            for (long left = len - start; left > 0; ) {
                int n = r.read(buf, 0, (int) Math.min(buf.length, left));
                if (n <= 0) break;
                left -= n;
                int i = 0;
                while (skip && i < n) skip = buf[i++] != '\n';
                if (i < n) out.write(buf, i, n - i);
            }
            out.closeEntry();
        } catch (IOException e) {
            out.closeEntry();  // (one unreadable file does not spoil the rest)
        }
    }

    private static final String PREVIOUS = "ikernel.previous.log";
    private static final int PREVIOUS_BYTES = 64 * 1024;

    // ProcessBuilder truncates ikernel.log even if the user only reopens the app to
    // share a failure. Keep one bounded tail per device, never a growing log history.
    static void beforeBoot(File home) {
        File previous = new File(home, PREVIOUS);
        File tmp = null;
        try (RandomAccessFile in = new RandomAccessFile(new File(home, "ikernel.log"), "r")) {
            long time = modified(in);
            long end = in.length();
            long start = Math.max(0, end - PREVIOUS_BYTES);
            in.seek(start == 0 ? 0 : start - 1);
            int preceding = start == 0 ? '\n' : in.read();
            byte[] data = new byte[(int) (end - start)];
            in.readFully(data);
            int offset = 0;
            if (preceding != '\n') {
                while (offset < data.length && data[offset++] != '\n') {}
            }
            if (offset == data.length) {
                previous.delete();
                return;
            }
            tmp = File.createTempFile("previous-boot-", ".tmp", home);
            try (FileOutputStream out = new FileOutputStream(tmp)) {
                out.write(data, offset, data.length - offset);
            }
            // Copying the tail on restart should not date the old failure to this boot.
            if (time > 0) tmp.setLastModified(time);
            if (!tmp.renameTo(previous)) previous.delete();
            else tmp = null;
        } catch (IOException ignored) {
            // First boot, or no space. Never mislabel an older boot or block startup.
            previous.delete();
        } finally {
            if (tmp != null) tmp.delete();
        }
    }

    /** This app's own log lines (an app reads no one else's), the last LOGCAT_TAIL bytes of them. */
    private static void logcat(ZipOutputStream out) throws IOException {
        Process p;
        try {
            p = new ProcessBuilder("logcat", "-d", "-v", "threadtime").redirectErrorStream(true).start();
        } catch (IOException | SecurityException e) {
            text(out, "logcat.txt", "logcat did not start: " + e + "\n");
            return;
        }
        try {
            writeLogcat(out, p.getInputStream(), (int) LOGCAT_TAIL);
        } finally {
            p.destroy();
        }
    }

    static void writeLogcat(ZipOutputStream out, InputStream source, int limit) throws IOException {
        byte[] ring = new byte[limit];
        long total = 0;
        boolean complete = true, startsLine = true;
        try (InputStream in = source) {
            byte[] buf = new byte[64 << 10];
            for (int n; (n = in.read(buf)) > 0; total += n)
                for (int i = 0; i < n; ) {
                    int at = (int) ((total + i) % ring.length), k = Math.min(n - i, ring.length - at);
                    // The last overwritten byte immediately precedes the retained tail.
                    if (total + i >= limit) startsLine = ring[at + k - 1] == '\n';
                    System.arraycopy(buf, i, ring, at, k);
                    i += k;
                }
        } catch (IOException ignored) {
            complete = false;  // Keep the bytes already read and the other files in the ZIP.
        }
        int size = (int) Math.min(total, limit);
        int start = total > limit ? (int) (total % limit) : 0;
        out.putNextEntry(new ZipEntry("logcat.txt"));
        out.write(ring, start, size - start);
        if (start > 0) out.write(ring, 0, start);
        out.closeEntry();

        String range;
        try {
            range = logcatRange(ring, start, size, startsLine);
        } catch (RuntimeException ignored) {
            range = "unavailable"; // Optional diagnostics must never cost the raw log.
        }
        text(out, "logcat-coverage.txt", "Bytes omitted by iDroid: " + (total - size)
                + "\nRead completed: " + complete + "\nFirst and last threadtime (device local): " + range
                + "\nAndroid may already have discarded earlier entries.\n");
    }

    // Only inspect fixed-width threadtime prefixes of complete lines. Never decode the log body.
    private static String logcatRange(byte[] ring, int start, int size, boolean startsLine) {
        String mask = "##-## ##:##:##.### ";
        byte[] stamp = new byte[mask.length()];
        byte[] first = null, last = new byte[mask.length() - 1];
        int length = startsLine ? 0 : -1;
        int at = start;
        for (int i = 0; i < size; i++) {
            byte b = ring[at++];
            if (at == ring.length) at = 0;
            if (b == '\n') {
                if (length == stamp.length) {
                    System.arraycopy(stamp, 0, last, 0, last.length);
                    if (first == null) first = last.clone();
                }
                length = 0;
            } else if (length >= 0 && length < stamp.length) {
                char expected = mask.charAt(length);
                if (expected == '#' ? b >= '0' && b <= '9' : b == expected) stamp[length++] = b;
                else length = -1;
            }
        }
        if (first == null) return "unavailable";
        return new String(first, java.nio.charset.StandardCharsets.US_ASCII) + " to "
                + new String(last, java.nio.charset.StandardCharsets.US_ASCII);
    }

    /** The newest of iOS's crash reports in a directory. */
    private static void crashReports(ZipOutputStream out, File dir) throws IOException {
        File[] files = dir.listFiles(File::isFile);
        if (files == null || files.length == 0) return;
        Arrays.sort(files, (x, y) -> Long.compare(y.lastModified(), x.lastModified()));
        String prefix = "crash/" + dir.getParentFile().getParentFile().getParentFile().getName() + "/";  // mobile/, root/
        for (int i = 0; i < Math.min(files.length, CRASH_REPORTS); i++)
            tail(out, prefix + files[i].getName(), files[i], CRASH_TAIL);
    }
}
