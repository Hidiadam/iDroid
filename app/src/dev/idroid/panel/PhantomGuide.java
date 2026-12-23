// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

/**
 * What the setup's background page tells the user to do about Android's child process limit.
 * Where Android has a switch for it, that takes two steps in Android's settings: showing
 * Developer options, and turning the switch on there. Android's reference says
 * {@code Settings.Global.DEVELOPMENT_SETTINGS_ENABLED} always returns 0 to third-party apps
 * (seen on Android 17; older versions return 1 while they are on), so 0 only means unknown. Both
 * steps are therefore kept actionable when the setting reads 0; holds nothing of Android's,
 * for the tests.
 */
enum PhantomGuide {
    /** Nothing to do: there is no limit, or it is lifted. */
    NOTHING,
    /** Step 1 status is unknown (0): keep both steps actionable, with step 1 skippable. */
    BOTH_STEPS,
    /** Step 1 is confirmed on (1): only step 2 (the switch in Developer options) remains. */
    TURN_SWITCH_ON,
    /** This Android has no switch: only a computer lifts the limit. */
    COMPUTER;

    /** Android 14 has the switch in Developer options, some 13s too; 12 does not. */
    private static final int FIRST_WITH_SWITCH = 33;

    /**
     * @param limited whether Android may still stop the app's processes, as far as it is known
     * @param developerOptions whether {@code DEVELOPMENT_SETTINGS_ENABLED} returned non-zero
     *                         (true = confirmed on; false = 0 / unknown)
     * @param sdk the Android version's API level
     */
    static PhantomGuide of(boolean limited, boolean developerOptions, int sdk) {
        if (!limited) return NOTHING;
        if (computerOnly(sdk)) return COMPUTER;
        return developerOptions ? TURN_SWITCH_ON : BOTH_STEPS;
    }

    /**
     * Whether only a computer lifts the limit on this Android version, which is also where the
     * user's word that ADB lifted it is taken: what ADB sets there (device_config) an app cannot
     * read. From 13 on the commands also turn off the monitor flag, which the app reads, and a
     * tap without them would boot iOS into the limit.
     */
    static boolean computerOnly(int sdk) {
        return sdk < FIRST_WITH_SWITCH;
    }

    /** Whether the page offers "I did it with ADB" beside the commands. */
    boolean takesWord() {
        return this == COMPUTER;
    }

    /** Whether the page shows the two steps. */
    boolean steps() {
        return this == BOTH_STEPS || this == TURN_SWITCH_ON;
    }

    /** Whether step 1's instructions and button are shown (unknown whether Developer options are on). */
    boolean showStep1() {
        return this == BOTH_STEPS;
    }

    /** Whether step 2's instructions and button are shown (always with the two-step guide). */
    boolean showStep2() {
        return steps();
    }

    /** Whether the ADB commands are on the page: a fallback behind a button where steps() are. */
    boolean commands(boolean asked) {
        return this == COMPUTER || steps() && asked;
    }
}
