// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.app.Activity;
import android.content.Context;
import android.content.SharedPreferences;
import android.os.Build;
import android.os.SystemClock;

import java.util.Map;

/** Keep only the last unexpected exit, independent of the panel Activity lifetime. */
final class ExitReport {
    private static final String KEY = "latest";
    private static Process watched; // guarded by Kernel.class
    private static long started;
    private static Context owner;

    static void watch(Context context, Process child) {
        Context app = context.getApplicationContext();
        owner = app;
        watched = child;
        started = SystemClock.elapsedRealtime();
        new Thread(() -> {
            try {
                child.waitFor();
                synchronized (Kernel.class) {
                    if (child == watched) finish();
                }
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }, "guest-exit").start();
    }

    // Called under the same lock before the next boot can truncate ikernel.log.
    static void finish() {
        Context c = owner;
        owner = null;
        Process child = watched;
        watched = null;
        if (child == null || child.isAlive()) return;
        int code = child.exitValue();
        if (!Kernel.expectedExit(code)) save(c, code, (SystemClock.elapsedRealtime() - started) / 1000,
                ExitSummary.category(Kernel.why(c)));
    }

    private static SharedPreferences prefs(Context c) {
        return c.getSharedPreferences("guest-exit", Context.MODE_PRIVATE);
    }

    // The last failure can predate the logs. Never include a different guest or app version.
    static synchronized String archiveDetail(Context c, String system) {
        try {
            return archiveDetail(prefs(c).getAll(), UpdateCheck.currentVersion(c), system);
        } catch (RuntimeException ignored) {
            return ""; // An unreadable preference must not prevent sharing the logs.
        }
    }

    static String archiveDetail(Map<String, ?> record, String version, String system) {
        if (!(record.get(KEY) instanceof String) || !version.equals(record.get("version"))
                || !system.equals(record.get("system")) || !(record.get("code") instanceof Integer)
                || !(record.get("seconds") instanceof Long) || !(record.get("time") instanceof String)) return "";
        int code = (Integer) record.get("code");
        long seconds = (Long) record.get("seconds");
        if (seconds < 0 || (code != 0 && Kernel.expectedExit(code))) return "";
        java.time.Instant time;
        try {
            time = java.time.Instant.parse((String) record.get("time"));
        } catch (java.time.format.DateTimeParseException ignored) {
            return "";
        }
        // Zero here means the kernel could not be launched.
        return "\n- Last recorded " + system + " failure (may be from an earlier boot): " + time
                + (code == 0 ? ", kernel launch failed" : ", status " + code + " after " + seconds + " s");
    }

    static synchronized void save(Context c, int code, long seconds, int category) {
        prefs(c).edit().clear().putString(KEY, java.util.UUID.randomUUID().toString())
                .putString("version", UpdateCheck.currentVersion(c)).putInt("api", Build.VERSION.SDK_INT)
                .putString("system", Device.current(c).system)
                .putString("time", java.time.Instant.now().truncatedTo(java.time.temporal.ChronoUnit.MINUTES).toString())
                .putInt("code", code).putLong("seconds", seconds).putInt("category", category).apply();
    }

    private static String format(Context c, SharedPreferences p) {
        int code = p.getInt("code", 0);
        String detail = code == 0 ? c.getString(R.string.exit_launch)
                : c.getString(R.string.exit_status, p.getLong("seconds", 0), code,
                        c.getResources().getStringArray(R.array.exit_categories)[p.getInt("category", 0)]);
        return "iDroid " + p.getString("version", "") + " / Android API " + p.getInt("api", 0)
                + " / " + p.getString("system", p.getBoolean("watch", false) ? "watchOS" : "iOS")
                + "\n" + p.getString("time", "") + "\n" + detail;
    }

    static void preview(Activity a) {
        String id, text;
        synchronized (ExitReport.class) {
            SharedPreferences p = prefs(a);
            id = p.getString(KEY, null);
            text = id == null ? null : format(a, p);
        }
        Dialogs.Builder dialog = Dialogs.builder(a).setTitle(R.string.exit_title)
                .setNegativeButton(android.R.string.cancel, null);
        if (text == null) dialog.setMessage(R.string.exit_empty);
        else dialog.setMessage(text)
                .setPositiveButton(R.string.exit_share, (d, w) -> LogShare.shareSummary(a, text))
                .setNeutralButton(R.string.exit_clear, (d, w) -> {
                    synchronized (ExitReport.class) {
                        if (id.equals(prefs(a).getString(KEY, null))) prefs(a).edit().clear().apply();
                    }
                });
        Dialogs.Modal shown = dialog.show();
        // "Clear" deletes the stored report; the share action stays accent-coloured.
        Dialogs.tint(shown, android.content.DialogInterface.BUTTON_NEUTRAL, R.color.error);
    }
}
