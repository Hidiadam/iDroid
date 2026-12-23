// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.content.Context;
import android.content.SharedPreferences;
import android.content.res.Configuration;

/**
 * User-selected appearance. The framework activities are not AppCompat, so an explicit
 * light/dark choice is applied by overriding the activity configuration in
 * {@link #wrap(Context)}; resource qualifiers and {@code getColor()} then agree.
 */
final class ThemePrefs {
    static final int SYSTEM = 0;
    static final int LIGHT = 1;
    static final int DARK = 2;

    private static final String PREFS = "panel";
    private static final String KEY = "ui_mode";
    private static final String KEY_MONET = "ui_monet";

    private ThemePrefs() {
    }

    static int mode(Context context) {
        return prefs(context).getInt(KEY, SYSTEM);
    }

    static void setMode(Context context, int mode) {
        prefs(context).edit().putInt(KEY, mode).apply();
    }

    /** Optional Android 12+ Monet wallpaper palette; defaults to the original green theme. */
    static boolean monet(Context context) {
        return android.os.Build.VERSION.SDK_INT >= 31
                && prefs(context).getBoolean(KEY_MONET, false);
    }

    static void setMonet(Context context, boolean enabled) {
        prefs(context).edit().putBoolean(KEY_MONET, enabled).apply();
    }

    private static int pick(Context c, int defRes, int monetDark, int monetLight) {
        if (!monet(c)) return c.getColor(defRes);
        return c.getColor(isDark(c) ? monetDark : monetLight);
    }

    static int bg(Context c) {
        return pick(c, R.color.bg,
                android.R.color.system_neutral1_1000, android.R.color.system_neutral1_50);
    }

    static int card(Context c) {
        return pick(c, R.color.card,
                android.R.color.system_neutral1_900, android.R.color.system_neutral1_0);
    }

    static int line(Context c) {
        return pick(c, R.color.line,
                android.R.color.system_neutral2_700, android.R.color.system_neutral2_200);
    }

    static int textPrimary(Context c) {
        return pick(c, R.color.text_primary,
                android.R.color.system_neutral1_50, android.R.color.system_neutral1_900);
    }

    static int textSecondary(Context c) {
        return pick(c, R.color.text_secondary,
                android.R.color.system_neutral2_200, android.R.color.system_neutral2_600);
    }

    static int accent(Context c) {
        return pick(c, R.color.accent,
                android.R.color.system_accent1_200, android.R.color.system_accent1_600);
    }

    static int ok(Context c) {
        return pick(c, R.color.ok,
                android.R.color.system_accent1_200, android.R.color.system_accent1_600);
    }

    static int info(Context c) {
        return pick(c, R.color.info,
                android.R.color.system_accent1_200, android.R.color.system_accent1_600);
    }

    static int inputFill(Context c) {
        return pick(c, R.color.dialog_input_fill,
                android.R.color.system_neutral1_800, android.R.color.system_neutral1_100);
    }

    static boolean isDark(Context context) {
        int night = context.getResources().getConfiguration().uiMode
                & Configuration.UI_MODE_NIGHT_MASK;
        if (mode(context) == LIGHT) return false;
        if (mode(context) == DARK) return true;
        return night == Configuration.UI_MODE_NIGHT_YES;
    }

    static Context wrap(Context base) {
        int mode = mode(base);
        if (mode == SYSTEM) return base;

        // Start from an empty override so density, screen size, keyboard and other
        // configuration changes keep propagating from the system/base context.
        Configuration override = new Configuration();
        int baseUiMode = base.getResources().getConfiguration().uiMode;
        override.uiMode = (baseUiMode & Configuration.UI_MODE_TYPE_MASK)
                | (mode == LIGHT ? Configuration.UI_MODE_NIGHT_NO : Configuration.UI_MODE_NIGHT_YES);
        return base.createConfigurationContext(override);
    }

    private static SharedPreferences prefs(Context context) {
        return context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }
}
