// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

public final class PhantomGuideTest {
    private static void check(PhantomGuide guide, boolean steps, boolean showStep1, boolean showStep2,
            boolean commandsWithoutAsk, boolean commandsWhenAsked) {
        if (guide.steps() != steps
                || guide.showStep1() != showStep1
                || guide.showStep2() != showStep2
                || guide.commands(false) != commandsWithoutAsk
                || guide.commands(true) != commandsWhenAsked) {
            throw new AssertionError("unexpected behavior for " + guide
                    + ": steps=" + guide.steps()
                    + " showStep1=" + guide.showStep1()
                    + " showStep2=" + guide.showStep2()
                    + " commands(false)=" + guide.commands(false)
                    + " commands(true)=" + guide.commands(true));
        }
    }

    private static void expect(boolean limited, boolean developerOptions, int sdk, PhantomGuide expected) {
        PhantomGuide actual = PhantomGuide.of(limited, developerOptions, sdk);
        if (actual != expected) {
            throw new AssertionError("of(" + limited + ", " + developerOptions + ", " + sdk + ") = "
                    + actual + ", want " + expected);
        }
    }

    public static void main(String[] args) {
        if (PhantomGuide.values().length != 4) {
            throw new AssertionError("untested PhantomGuide constants");
        }

        check(PhantomGuide.NOTHING, false, false, false, false, false);
        check(PhantomGuide.BOTH_STEPS, true, true, true, false, true);
        check(PhantomGuide.TURN_SWITCH_ON, true, false, true, false, true);
        check(PhantomGuide.COMPUTER, false, false, false, true, true);

        // No limit or already lifted: no guide on any Android version, even if ADB was opened before.
        for (int sdk : new int[]{30, 31, 32, 33, 34, 35, 36, 37}) {
            for (boolean devOpts : new boolean[]{false, true}) {
                expect(false, devOpts, sdk, PhantomGuide.NOTHING);
            }
        }

        // Android 12 and 12L (API 31, 32): no switch, ADB commands immediately, no steps.
        for (int sdk : new int[]{30, 31, 32}) {
            for (boolean devOpts : new boolean[]{false, true}) {
                expect(true, devOpts, sdk, PhantomGuide.COMPUTER);
            }
        }

        // Android 13+ (API 33+): 0 = unknown keeps both steps actionable; 1 = confirmed on hides step 1.
        for (int sdk : new int[]{33, 34, 35, 36, 37}) {
            expect(true, false, sdk, PhantomGuide.BOTH_STEPS);
            expect(true, true, sdk, PhantomGuide.TURN_SWITCH_ON);
        }

        // When DEVELOPMENT_SETTINGS_ENABLED reads 0 (unknown, e.g. Android 17+ or still hidden),
        // both step 1 (skippable) and step 2 (instructions + button) must be actionable.
        PhantomGuide unknown = PhantomGuide.of(true, false, 37);
        PhantomGuide confirmed = PhantomGuide.of(true, true, 34);
        PhantomGuide done = PhantomGuide.of(false, false, 37);
        if (unknown != PhantomGuide.BOTH_STEPS || !unknown.steps()
                || !unknown.showStep1() || !unknown.showStep2() || unknown.commands(false))
            throw new AssertionError("0 = unknown must keep both steps actionable");
        if (confirmed != PhantomGuide.TURN_SWITCH_ON || !confirmed.steps()
                || confirmed.showStep1() || !confirmed.showStep2()
                || confirmed.commands(false) || !confirmed.commands(true))
            throw new AssertionError("1 = confirmed on must show step 2 only");
        if (done != PhantomGuide.NOTHING || done.steps() || done.showStep1() || done.showStep2() || done.commands(true))
            throw new AssertionError("lifted");

        // "I did it with ADB" only where the app cannot see what ADB did (Android 12 and 12L):
        // from 13 on the commands turn off the flag the app reads, so no word is taken there.
        for (PhantomGuide g : PhantomGuide.values())
            if (g.takesWord() != (g == PhantomGuide.COMPUTER))
                throw new AssertionError("takesWord for " + g);
        for (int sdk : new int[]{31, 32})
            if (!PhantomGuide.computerOnly(sdk)) throw new AssertionError("computerOnly(" + sdk + ")");
        for (int sdk : new int[]{33, 34, 35, 36, 37})
            if (PhantomGuide.computerOnly(sdk)) throw new AssertionError("computerOnly(" + sdk + ")");
    }
}
