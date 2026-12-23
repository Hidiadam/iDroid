// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.panel;

public final class PhoneDisplayTest {
    public static void main(String[] args) throws Exception {
        navigationBar();
        // A 1488 x 2266 panel fitted in a 2400 x 1080 view spans x = 378..2022.
        // With a portrait surface those edges must both fit inside its 1080 pixels.
        float shortAxis = PhoneDisplay.surfaceScale(2400, 1080);
        float longAxis = PhoneDisplay.surfaceScale(1080, 2400);
        if (Math.round(378 * shortAxis) != 170 || Math.round(2022 * shortAxis) != 910
                || Math.round(1080 * longAxis) != 2400 || Math.round(-200 * shortAxis) != -90)
            throw new AssertionError("rotated or zoomed surface");
        if (PhoneDisplay.surfaceScale(2400, 2400) != 1f || PhoneDisplay.surfaceScale(0, 1080) != 1f
                || PhoneDisplay.surfaceScale(1080, 0) != 1f)
            throw new AssertionError("settled or detached surface");
        java.nio.file.Path root = java.nio.file.Files.createTempDirectory("phone-scale");
        java.nio.file.Path cache = root.resolve("private/var/containers/Shared/SystemGroup/"
                + "systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist");
        try {
            java.nio.file.Files.createDirectories(cache.getParent());
            for (int from : new int[]{0, 2, 3}) for (int to : new int[]{2, 3}) {
                java.nio.file.Files.write(cache, new byte[]{1});
                if (!PhoneDisplay.refreshScale(root.toFile(), from, to)
                        || java.nio.file.Files.exists(cache) != (from == to))
                    throw new AssertionError(from + " -> " + to);
            }
        } finally {
            for (java.nio.file.Path p = cache; p.startsWith(root); p = p.getParent())
                java.nio.file.Files.deleteIfExists(p);
        }
        if (!new PhoneDisplay(-1, 0).standard()) throw new AssertionError();
        if (!new PhoneDisplay(390, 3).mode().equals("1170x2532")) throw new AssertionError();
        if (!new PhoneDisplay(390, 2).mode().equals("780x1688")) throw new AssertionError();
        // On a 20:9 panel, the fixed preset must use the firmware layout at either scale.
        PhoneDisplay fixed = new PhoneDisplay(PhoneDisplay.IPHONE_14, 3, false, 1080, 2400);
        if (fixed.requestedWidth != PhoneDisplay.IPHONE_14 || fixed.points != 390
                || fixed.effective(java.util.Collections.emptyList()) != null || !fixed.standard())
            throw new AssertionError(fixed.spec());
        PhoneDisplay saver = new PhoneDisplay(PhoneDisplay.IPHONE_14, PhoneDisplay.AUTO, true, 1080, 2400);
        if (!saver.spec().equals("780x1688@2")) throw new AssertionError(saver.spec());
        if (!fixed.effective(java.util.Arrays.asList("--phone-display", "1170x2598@3"))
                .spec().equals("1170x2598@3")) throw new AssertionError("tall override of fixed preset");
        PhoneDisplay tall = new PhoneDisplay(390, 3, false, 1200, 2670);
        if (!tall.spec().equals("1170x2604@3") || tall.standard()) throw new AssertionError(tall.spec());
        if (!new PhoneDisplay(390, 3, true, 1200, 2670).spec().equals(tall.spec()))
            throw new AssertionError("manual 3x in saver");
        if (!tall.effective(java.util.Arrays.asList("--phone-display", tall.spec())).spec().equals(tall.spec()))
            throw new AssertionError("tall override");
        // Option-like values and program arguments are not options.
        if (!tall.effective(java.util.Arrays.asList("--only", "--panel")).spec().equals(tall.spec()))
            throw new AssertionError("value --panel");
        if (!tall.effective(java.util.Arrays.asList("--only", "--phone-display", "/bin/example")).spec().equals(tall.spec()))
            throw new AssertionError("value --phone-display");
        if (!tall.effective(java.util.Arrays.asList("/bin/example", "--phone-display", "780x1688@2")).spec().equals(tall.spec()))
            throw new AssertionError("program argument");
        // The kernel command must not suppress the app's own --phone-display for those.
        if (PhoneDisplay.overrides(java.util.Arrays.asList("--only", "--phone-display", "/bin/example"))
                || PhoneDisplay.overrides(java.util.Arrays.asList("/bin/example", "--phone-display", "780x1688@2"))
                || PhoneDisplay.overrides(java.util.Arrays.asList("--only", "--panel")))
            throw new AssertionError("non-option --phone-display");
        if (!PhoneDisplay.overrides(java.util.Arrays.asList("--phone-display", "780x1688@2"))
                || !PhoneDisplay.overrides(java.util.Arrays.asList("--keyboard", "0", "1", "2", "3", "u", "n",
                        "--phone-display", "780x1688@2")))
            throw new AssertionError("real --phone-display");
        try {
            tall.effective(java.util.Arrays.asList("--phone-display", "780x1688@2", "--phone-display"));
            throw new AssertionError("trailing --phone-display without value");
        } catch (IllegalArgumentException expected) { }
        if (!new PhoneDisplay(390, 3, false, 1600, 2400).standard()) throw new AssertionError("tablet fallback");
        if (!new PhoneDisplay(406, 3).spec().equals("1218x2634@3")) throw new AssertionError();
        if (!new PhoneDisplay(406, 2).spec().equals("812x1756@2")) throw new AssertionError();
        if (!new PhoneDisplay(406, 3, false, 1220, 2712).spec().equals("1218x2706@3"))
            throw new AssertionError("406 pt on a tall phone");
        // A 1080 x 2340 panel (Galaxy A56 / S25): 360 pt at 3x is its own pixels, 390 pt draws more.
        PhoneDisplay a56 = new PhoneDisplay(360, 3, false, 1080, 2340);
        if (!a56.spec().equals("1080x2340@3") || !a56.nativeFit()) throw new AssertionError(a56.spec());
        PhoneDisplay a56Auto = new PhoneDisplay(PhoneDisplay.AUTO, 3, false, 1080, 2340);
        if (a56Auto.requestedWidth != PhoneDisplay.AUTO || !a56Auto.spec().equals("1080x2340@3")
                || !a56Auto.nativeFit() || a56Auto.autoFit() != PhoneDisplay.AutoFit.NATIVE)
            throw new AssertionError(a56Auto.spec());
        PhoneDisplay fhd20x9Auto = new PhoneDisplay(PhoneDisplay.AUTO, 3, false, 1080, 2400);
        if (!fhd20x9Auto.spec().equals("1080x2400@3") || !fhd20x9Auto.nativeFit()
                || fhd20x9Auto.autoFit() != PhoneDisplay.AutoFit.NATIVE)
            throw new AssertionError(fhd20x9Auto.spec());
        PhoneDisplay qhdAuto = new PhoneDisplay(PhoneDisplay.AUTO, 3, false, 1440, 3120);
        if (!qhdAuto.spec().equals("1170x2538@3") || qhdAuto.autoFit() != PhoneDisplay.AutoFit.FITS)
            throw new AssertionError(qhdAuto.spec());
        PhoneDisplay hdAuto2x = new PhoneDisplay(PhoneDisplay.AUTO, 2, false, 720, 1600);
        if (!hdAuto2x.spec().equals("720x1600@2") || !hdAuto2x.nativeFit()
                || hdAuto2x.autoFit() != PhoneDisplay.AutoFit.NATIVE)
            throw new AssertionError(hdAuto2x.spec());
        // No supported width fits 720p at 3x: preserve 3x quality, fall back to 320 pt (MIN_WIDTH).
        PhoneDisplay hdAuto3x = new PhoneDisplay(PhoneDisplay.AUTO, 3, false, 720, 1600);
        if (hdAuto3x.points != 320 || hdAuto3x.scale != 3 || !hdAuto3x.spec().equals("960x2136@3")
                || hdAuto3x.nativeFit() || hdAuto3x.autoFit() != PhoneDisplay.AutoFit.MIN_WIDTH)
            throw new AssertionError(hdAuto3x.spec());
        // Auto width + Auto quality: 3x normally (360 pt on 1080p), 2x under Battery Saver (390 pt).
        PhoneDisplay autoBothNormal = new PhoneDisplay(PhoneDisplay.AUTO, PhoneDisplay.AUTO, false, 1080, 2340);
        if (autoBothNormal.quality != PhoneDisplay.AUTO || !autoBothNormal.spec().equals("1080x2340@3")
                || autoBothNormal.autoFit() != PhoneDisplay.AutoFit.NATIVE)
            throw new AssertionError(autoBothNormal.spec());
        PhoneDisplay autoBothSaver = new PhoneDisplay(PhoneDisplay.AUTO, PhoneDisplay.AUTO, true, 1080, 2340);
        if (autoBothSaver.quality != PhoneDisplay.AUTO || !autoBothSaver.spec().equals("780x1692@2")
                || autoBothSaver.autoFit() != PhoneDisplay.AutoFit.FITS)
            throw new AssertionError(autoBothSaver.spec());
        // Stock aspect-ratio fallback below 844/390 (e.g. 1080x2280): uses 390 pt neutral FALLBACK, not MIN_WIDTH.
        PhoneDisplay shortAspectAuto = new PhoneDisplay(PhoneDisplay.AUTO, 3, false, 1080, 2280);
        if (shortAspectAuto.points != 390 || !shortAspectAuto.standard()
                || shortAspectAuto.autoFit() != PhoneDisplay.AutoFit.FALLBACK)
            throw new AssertionError(shortAspectAuto.spec() + " " + shortAspectAuto.autoFit());
        // Tablet (1600x2400): 1170x2532 exceeds height 2400, so it is FALLBACK, not FITS.
        PhoneDisplay tabletAuto = new PhoneDisplay(PhoneDisplay.AUTO, 3, false, 1600, 2400);
        if (!tabletAuto.standard() || tabletAuto.autoFit() != PhoneDisplay.AutoFit.FALLBACK)
            throw new AssertionError(tabletAuto.spec() + " " + tabletAuto.autoFit());
        // Unknown panel dimensions (0x0): neutral FALLBACK.
        PhoneDisplay unknownAuto = new PhoneDisplay(PhoneDisplay.AUTO, 3, false, 0, 0);
        if (!unknownAuto.standard() || unknownAuto.autoFit() != PhoneDisplay.AutoFit.FALLBACK)
            throw new AssertionError(unknownAuto.spec() + " " + unknownAuto.autoFit());
        PhoneDisplay a56Stock = new PhoneDisplay(390, 3, false, 1080, 2340);
        if (!a56Stock.spec().equals("1170x2538@3") || a56Stock.nativeFit()) throw new AssertionError(a56Stock.spec());
        if (new PhoneDisplay(360, 3).nativeFit()) throw new AssertionError("no panel, no native fit");
        // ikernel refuses a --phone-display width it does not know, and iOS does not boot: these
        // are the widths kernel/identity.cpp accepts and tests/host/identitytest.cpp checks.
        if (!java.util.Arrays.equals(PhoneDisplay.WIDTHS, new int[] {320, 346, 360, 390, 406, 460, 520}))
            throw new AssertionError("PhoneDisplay.WIDTHS changed: change kernel/identity.cpp too");
        checkNativeRim();
        PhoneDisplay stock = new PhoneDisplay(390, 3);
        if (stock.effective(java.util.Collections.emptyList()) != null) throw new AssertionError();
        if (!stock.effective(java.util.Arrays.asList("--phone-display", stock.spec(),
                "--phone-display", "780x1688@2")).mode().equals("780x1688")) throw new AssertionError();
        try {
            stock.effective(java.util.Arrays.asList("--phone-display", "123x456@2"));
            throw new AssertionError();
        } catch (IllegalArgumentException expected) { }
        for (int w : PhoneDisplay.WIDTHS) {
            for (int side : new int[]{2600, 2670, 2800, 2801}) {
                PhoneDisplay other = new PhoneDisplay(w, 3, false, 1200, side);
                PhoneDisplay base = new PhoneDisplay(390, 3, false, 1200, side);
                if (!base.effective(java.util.Arrays.asList("--phone-display", other.spec())).spec().equals(other.spec()))
                    throw new AssertionError(other.spec());
                if (side > 2800 && !other.spec().equals(new PhoneDisplay(w, 3).spec()))
                    throw new AssertionError("above 21:9");
            }
            PhoneDisplay fast = new PhoneDisplay(w, 2), full = new PhoneDisplay(w, 3);
            if (fast.height * 3 != full.height * 2 || fast.width * 3 != full.width * 2
                    || full.height % 2 != 0 || full.width % 2 != 0) throw new AssertionError(w);
            for (boolean saving : new boolean[]{false, true}) {
                PhoneDisplay auto = new PhoneDisplay(w, PhoneDisplay.AUTO, saving);
                if (auto.quality != PhoneDisplay.AUTO || !auto.spec().equals((saving ? fast : full).spec()))
                    throw new AssertionError(auto.spec());
                if (!new PhoneDisplay(w, 3, saving).spec().equals(full.spec())
                        || !new PhoneDisplay(w, 2, saving).spec().equals(fast.spec()))
                    throw new AssertionError("manual");
                if (auto.effective(java.util.Arrays.asList("--panel", "1170x2532@460")) != null)
                    throw new AssertionError("explicit panel");
                PhoneDisplay forced = saving ? full : fast;
                if (!auto.effective(java.util.Arrays.asList("--phone-display", forced.spec()))
                        .spec().equals(forced.spec())) throw new AssertionError("override");
                if ((auto.effective(java.util.Collections.emptyList()) == null) != (w == 390 && !saving))
                    throw new AssertionError("standard");
            }
            for (PhoneDisplay p : new PhoneDisplay[]{fast, full})
                System.out.println(p.mode() + "@" + p.scale);
        }
    }

    private static void checkNativeRim() {
        float band = 5f / 25.4f * 500;
        // A centered 780 x 1688 frame in a 1440 x 3120 host at 500 dpi.
        if (PhoneDisplay.snapToHostRim(806, 3120, 716, 2404, band) != 806
                || PhoneDisplay.snapToHostRim(2314, 3120, 716, 2404, band) != 2314)
            throw new AssertionError("taps inside the frame keep their positions");
        if (PhoneDisplay.snapToHostRim(50, 3120, 716, 2404, band) != 716
                || PhoneDisplay.snapToHostRim(3060, 3120, 716, 2404, band) != 2404)
            throw new AssertionError("touches at the host rim reach the frame edge");
        if (PhoneDisplay.snapToHostRim(2613, 2712, 3, 2709, band) != 2613)
            throw new AssertionError("the band starts at the host edge with thin black bars");
    }

    private static void navigationBar() {
        // Pixel 10 Pro with the 63 px gesture bar visible. Rounding to even points
        // should leave less than the existing one-point fit tolerance in PanelView.
        PhoneDisplay pixel = new PhoneDisplay(390, 3, false, 1080, 2410, 63);
        if (!pixel.spec().equals("1170x2544@3")
                || Math.abs(1080f * pixel.height / pixel.width - 2347) > 1080f / 320)
            throw new AssertionError(pixel.spec());
        PhoneDisplay saving = new PhoneDisplay(390, PhoneDisplay.AUTO, true, 1080, 2410, 63);
        if (!saving.spec().equals("780x1696@2")) throw new AssertionError(saving.spec());
        for (String mode : new String[] {"1170x2610@3", "1170x2544@3", "1170x2532@3"}) {
            PhoneDisplay forced = pixel.effective(java.util.Arrays.asList("--phone-display", mode));
            if (!mode.equals(forced.spec())) throw new AssertionError(forced.spec());
        }
        // #2982 has 2329 usable pixels. The kernel requires at least the stock aspect.
        PhoneDisplay cmf = new PhoneDisplay(390, 3, false, 1080, 2392, 63);
        if (!cmf.standard()) throw new AssertionError(cmf.spec());
        if (!PhoneDisplay.navigationSeam(1080, 2329, 2329f * cmf.width / cmf.height)
                || PhoneDisplay.navigationSeam(1080, 2329, 1052)
                || PhoneDisplay.navigationSeam(1080, 2410, 1079)
                || PhoneDisplay.navigationSeam(2329, 1080, 2328))
            throw new AssertionError("navigation bar seam bounds");
        PhoneDisplay auto = new PhoneDisplay(PhoneDisplay.AUTO, 3, false, 1080, 2392, 63);
        if (auto.points != 360 || auto.autoFit() != PhoneDisplay.AutoFit.FALLBACK) throw new AssertionError(auto.spec());
        PhoneDisplay nativeArea = new PhoneDisplay(PhoneDisplay.AUTO, 3, false, 1080, 2403, 63);
        if (!nativeArea.nativeFit()) throw new AssertionError(nativeArea.spec());
        for (int height : new int[] {0, 1620, 2600}) {
            if (!new PhoneDisplay(390, 3, false, 1080, height, 100).standard())
                throw new AssertionError("non-phone aspect " + height);
        }
    }
}
