// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

public class WifiScanGateTest {
    private static void check(boolean ok, String label) {
        if (!ok) throw new AssertionError("FAIL: " + label);
    }

    public static void main(String[] args) {
        WifiScanGate gate = new WifiScanGate(30_000L);

        // Denied when location permission or location toggle is unavailable.
        check(!gate.canQuery(false, 1_000L), "disallowed identity blocks scan");
        check(gate.canQuery(true, 1_000L), "allowed identity permits initial scan");

        // SecurityException enters cooldown starting at nowMs.
        gate.onDenied(10_000L);
        check(!gate.canQuery(true, 10_000L), "blocked immediately after denial");
        check(!gate.canQuery(true, 39_999L), "blocked before cooldown expires");
        check(!gate.canQuery(false, 50_000L), "still blocked after expiry if identity disallowed");
        check(gate.canQuery(true, 40_000L), "permitted once cooldown expires");

        // Repeated denial after expiry extends cooldown from the new failure timestamp.
        gate.onDenied(40_000L);
        check(!gate.canQuery(true, 69_999L), "repeated denial extends cooldown");
        check(gate.canQuery(true, 70_000L), "permitted after extended cooldown");

        // A successful query clears any active cooldown immediately.
        gate.onDenied(100_000L);
        check(!gate.canQuery(true, 105_000L), "active cooldown before success");
        gate.onAllowed();
        check(gate.canQuery(true, 105_000L), "success clears cooldown immediately");

        // Elapsed time starting at 0 must not collide with any sentinel value.
        gate.onDenied(-10_000L);
        check(!gate.canQuery(true, 0L), "cooldown works around zero timestamp");
        check(gate.canQuery(true, 20_000L), "cooldown expires past zero timestamp");

        // Wraparound-safe comparison near Long.MAX_VALUE.
        long nearMax = Long.MAX_VALUE - 5_000L;
        gate.onDenied(nearMax);
        check(!gate.canQuery(true, nearMax + 1_000L), "cooldown holds before Long.MAX_VALUE wrap");
        check(!gate.canQuery(true, nearMax + 29_999L), "cooldown holds across Long.MAX_VALUE wrap");
        check(gate.canQuery(true, nearMax + 30_000L), "cooldown expires across Long.MAX_VALUE wrap");

        // Non-positive backoff falls back to the default duration.
        WifiScanGate fallback = new WifiScanGate(0L);
        fallback.onDenied(1_000L);
        check(!fallback.canQuery(true, 1_000L + WifiScanGate.DENIED_BACKOFF_MS - 1L),
                "default backoff applies when constructor receives 0");
        check(fallback.canQuery(true, 1_000L + WifiScanGate.DENIED_BACKOFF_MS),
                "default backoff expires at DENIED_BACKOFF_MS");

        System.out.println("WifiScanGateTest: ok");
    }
}
