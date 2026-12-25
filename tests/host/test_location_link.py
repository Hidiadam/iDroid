# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify LocationLink ordering, coarse-jump filtering, and CarPlay dual-provider switching."""

from pathlib import Path
import subprocess
import tempfile
import unittest


PANEL = Path(__file__).resolve().parents[2] / "app/src/dev/idroid/panel"

STUBS = {
    "android.Manifest": """
        public static class permission {
            public static final String ACCESS_FINE_LOCATION = "fine";
            public static final String ACCESS_COARSE_LOCATION = "coarse";
        }
    """,
    "android.app.Activity": """
        public void requestPermissions(String[] p, int code) {}
    """,
    "android.content.Context": """
        public static final int MODE_PRIVATE = 0;
        public boolean granted = true;
        public boolean fineGranted = true;
        public boolean coarseGranted = true;
        public final android.location.LocationManager lm = new android.location.LocationManager();
        public int checkSelfPermission(String p) {
            if (!granted) return -1;
            if ("fine".equals(p)) return fineGranted ? 0 : -1;
            if ("coarse".equals(p)) return coarseGranted ? 0 : -1;
            return -1;
        }
        public Context getApplicationContext() { return this; }
        public java.util.concurrent.Executor getMainExecutor() { return Runnable::run; }
        public <T> T getSystemService(Class<T> type) {
            return type.isInstance(lm) ? type.cast(lm) : null;
        }
        public SharedPreferences getSharedPreferences(String n, int m) { return null; }
    """,
    "android.content.SharedPreferences": """
        public boolean getBoolean(String k, boolean d) { return d; }
        public Editor edit() { return new Editor(); }
        public static class Editor {
            public Editor putBoolean(String k, boolean v) { return this; }
            public void apply() {}
        }
    """,
    "android.content.pm.PackageManager": "public static final int PERMISSION_GRANTED = 0;",
    "android.location.Location": """
        public long timeNs;
        public boolean hasAcc;
        public float acc;
        public double lat, lon;
        public Location() {}
        public Location(long timeNs, boolean hasAcc, float acc) {
            this.timeNs = timeNs;
            this.hasAcc = hasAcc;
            this.acc = acc;
        }
        public long getElapsedRealtimeNanos() { return timeNs; }
        public boolean hasAccuracy() { return hasAcc; }
        public float getAccuracy() { return acc; }
        public double getLatitude() { return lat; }
        public double getLongitude() { return lon; }
        public boolean hasAltitude() { return false; }
        public double getAltitude() { return 0; }
        public boolean hasVerticalAccuracy() { return false; }
        public float getVerticalAccuracyMeters() { return 0; }
        public boolean hasSpeed() { return false; }
        public float getSpeed() { return 0; }
        public boolean hasBearing() { return false; }
        public float getBearing() { return 0; }
    """,
    "android.location.LocationListener": """
        public void onLocationChanged(Location loc);
        public void onStatusChanged(String provider, int status, android.os.Bundle extras);
        public void onProviderEnabled(String provider);
        public void onProviderDisabled(String provider);
    """,
    "android.location.LocationRequest": """
        public static final int QUALITY_HIGH_ACCURACY = 100;
        public static final int QUALITY_BALANCED_POWER_ACCURACY = 102;
        public final long intervalMillis;
        public final int quality;
        LocationRequest(long intervalMillis, int quality) {
            this.intervalMillis = intervalMillis;
            this.quality = quality;
        }
        public int getQuality() { return quality; }
        public static final class Builder {
            private final long intervalMillis;
            private int quality = QUALITY_BALANCED_POWER_ACCURACY;
            public Builder(long intervalMillis) { this.intervalMillis = intervalMillis; }
            public Builder setMinUpdateIntervalMillis(long ms) { return this; }
            public Builder setQuality(int q) { this.quality = q; return this; }
            public LocationRequest build() { return new LocationRequest(intervalMillis, quality); }
        }
    """,
    "android.location.LocationManager": """
        public static final String GPS_PROVIDER = "gps", FUSED_PROVIDER = "fused", NETWORK_PROVIDER = "network";
        public final java.util.List<String> registered = new java.util.ArrayList<>();
        public final java.util.List<Integer> qualities = new java.util.ArrayList<>();
        public final java.util.Set<String> failSecurity = new java.util.HashSet<>();
        public final java.util.Map<String, Location> lastKnown = new java.util.HashMap<>();
        public LocationListener activeListener;
        public boolean hasProvider(String p) { return FUSED_PROVIDER.equals(p) || GPS_PROVIDER.equals(p); }
        public java.util.List<String> getAllProviders() {
            return java.util.Arrays.asList(GPS_PROVIDER, FUSED_PROVIDER, NETWORK_PROVIDER);
        }
        public void requestLocationUpdates(String p, long minTime, float minDist, LocationListener l, android.os.Looper looper) {
            if (failSecurity.contains(p)) throw new SecurityException("denied: " + p);
            registered.add(p);
            qualities.add(LocationRequest.QUALITY_BALANCED_POWER_ACCURACY);
            activeListener = l;
        }
        public void requestLocationUpdates(String p, LocationRequest req, java.util.concurrent.Executor ex, LocationListener l) {
            if (failSecurity.contains(p)) throw new SecurityException("denied: " + p);
            registered.add(p);
            qualities.add(req.getQuality());
            activeListener = l;
        }
        public Location getLastKnownLocation(String p) { return lastKnown.get(p); }
        public void removeUpdates(LocationListener l) {
            if (activeListener == l) {
                activeListener = null;
                registered.clear();
                qualities.clear();
            }
        }
    """,
    "android.os.Build": "public static class VERSION { public static int SDK_INT = 36; }",
    "android.os.Bundle": "",
    "android.os.Looper": "public static Looper getMainLooper() { return new Looper(); }",
    "android.os.SystemClock": """
        public static long elapsedNs = 10_000_000_000L;
        public static long elapsedRealtimeNanos() { return elapsedNs; }
    """,
    "android.util.Log": "public static int w(String t, String m, Throwable e) { return 0; }",
    "dev.idroid.panel.BatteryLink": """
        static final java.util.List<byte[]> posted = new java.util.ArrayList<>();
        static void post(android.content.Context c, byte[] b) { posted.add(b); }
    """,
    "dev.idroid.panel.CarPlay": """
        static final class Link {}
        static volatile Link active;
        static Link route() { return active; }
    """,
    "dev.idroid.panel.Device": """
        static final Device PHONE = new Device();
        static Device current(android.content.Context c) { return PHONE; }
    """,
    "dev.idroid.panel.MotionAxes": """
        static float filterSpeed(boolean h, float v) { return v; }
        static float filterCourse(boolean hb, float b, boolean hs, float s) { return b; }
    """,
}

DRIVER = """package dev.idroid.panel;

import android.content.Context;
import android.location.Location;
import android.location.LocationManager;
import android.location.LocationRequest;
import java.util.Arrays;

public class LocationFilterTest {
    private static void check(boolean ok, String msg) {
        if (!ok) throw new AssertionError(msg);
    }

    public static void main(String[] args) {
        long t0 = 10_000_000_000L; // 10 s
        // Before any high-precision fix, accept coarse or unknown fixes.
        check(LocationLink.shouldAcceptFix(true, 120f, t0, 0), "initial coarse fix");
        check(LocationLink.shouldAcceptFix(false, 0f, t0, 0), "initial unknown-acc fix");

        // Reject out-of-order stale fixes (e.g. delayed Fused callback older than latest GNSS fix).
        check(!LocationLink.shouldAcceptFix(true, 8f, t0 - 1_000_000L, t0), "reject older fix");
        check(!LocationLink.shouldAcceptFix(true, 5f, t0 - 800_000_000L, t0), "reject 0.8s older fix");

        // Within 3 s hold window: accept accurate fixes (<= 60 m), reject coarse (> 60 m) or unknown.
        check(LocationLink.shouldAcceptFix(true, 10f, t0, t0), "same timestamp accurate fix");
        check(LocationLink.shouldAcceptFix(true, 55f, t0 + 1_000_000_000L, t0), "within hold <= 60m");
        check(LocationLink.shouldAcceptFix(true, 60f, t0 + 3_000_000_000L, t0), "boundary 60m at 3s");
        check(!LocationLink.shouldAcceptFix(true, 61f, t0 + 1_000_000_000L, t0), "reject 61m coarse jump");
        check(!LocationLink.shouldAcceptFix(false, 10f, t0 + 1_000_000_000L, t0), "reject missing accuracy in hold");

        // After 3 s hold expires (tunnel / underground garage): accept coarse fallback immediately.
        check(LocationLink.shouldAcceptFix(true, 180f, t0 + 3_000_000_001L, t0), "fallback after 3s");
        check(LocationLink.shouldAcceptFix(false, 0f, t0 + 4_000_000_000L, t0), "unknown acc fallback after 3s");

        // End-to-end provider switching & filtering through start/setDemanded/onLocationChanged/onCarPlayRouteChanged/stop.
        Context app = new Context();
        android.os.Build.VERSION.SDK_INT = 36;
        android.os.SystemClock.elapsedNs = t0;
        CarPlay.active = null;
        BatteryLink.posted.clear();
        Object link1 = new Object();
        LocationLink.attach(app, link1);
        LocationLink.setDemand(app, link1, LocationLink.DEMAND_OFF);
        LocationLink.start(app);
        check(app.lm.activeListener == null && app.lm.registered.isEmpty(),
                "idle guest with no location demand must not register providers: " + app.lm.registered);

        LocationLink.setDemand(app, link1, LocationLink.DEMAND_BALANCED);
        check(app.lm.registered.equals(Arrays.asList(LocationManager.FUSED_PROVIDER)),
                "normal mode must use FUSED only when demanded: " + app.lm.registered);
        check(app.lm.qualities.equals(Arrays.asList(LocationRequest.QUALITY_BALANCED_POWER_ACCURACY)),
                "balanced demand must request QUALITY_BALANCED_POWER_ACCURACY: " + app.lm.qualities);

        LocationLink.setDemand(app, link1, LocationLink.DEMAND_HIGH);
        check(app.lm.qualities.equals(Arrays.asList(LocationRequest.QUALITY_HIGH_ACCURACY)),
                "high demand with fine permission must request QUALITY_HIGH_ACCURACY: " + app.lm.qualities);

        // Fresh high-precision fix is accepted and establishes the hold window.
        app.lm.activeListener.onLocationChanged(new Location(t0, true, 8f));
        check(BatteryLink.posted.size() == 1, "high-precision fix must be posted");
        // Coarse jump and older out-of-order fix are suppressed.
        android.os.SystemClock.elapsedNs = t0 + 500_000_000L;
        app.lm.activeListener.onLocationChanged(new Location(t0 + 500_000_000L, true, 90f));
        app.lm.activeListener.onLocationChanged(new Location(t0 - 100_000_000L, true, 6f));
        check(BatteryLink.posted.size() == 1, "coarse and out-of-order fixes must be suppressed");

        // Future-dated precise fix is clamped to elapsedRealtimeNanos() and must not freeze the stream.
        android.os.SystemClock.elapsedNs = t0 + 1_000_000_000L;
        app.lm.activeListener.onLocationChanged(new Location(t0 + 60_000_000_000L, true, 6f));
        check(BatteryLink.posted.size() == 2, "clamped future fix must be posted");
        android.os.SystemClock.elapsedNs = t0 + 1_500_000_000L;
        app.lm.activeListener.onLocationChanged(new Location(t0 + 1_500_000_000L, true, 8f));
        check(BatteryLink.posted.size() == 3, "subsequent valid fix after future timestamp must not be blocked");

        // CarPlay becomes active without waiting for another location fix -> immediate GPS + FUSED upgrade.
        CarPlay.active = new CarPlay.Link();
        LocationLink.onCarPlayRouteChanged();
        check(app.lm.registered.equals(Arrays.asList(LocationManager.GPS_PROVIDER, LocationManager.FUSED_PROVIDER)),
                "CarPlay connect without fix must immediately register GPS + FUSED: " + app.lm.registered);
        // Filter state preserved across upgrade: an older fix is still rejected.
        app.lm.activeListener.onLocationChanged(new Location(t0 + 1_000_000_000L, true, 5f));
        check(BatteryLink.posted.size() == 3, "stale fix after provider upgrade must stay rejected");

        // CarPlay disconnects without waiting for a location callback -> immediate drop back to FUSED.
        CarPlay.active = null;
        LocationLink.onCarPlayRouteChanged();
        check(app.lm.registered.equals(Arrays.asList(LocationManager.FUSED_PROVIDER)),
                "CarPlay disconnect without fix must immediately return to FUSED only: " + app.lm.registered);

        // Tunnel fallback (> 3 s after last precise fix) is accepted.
        android.os.SystemClock.elapsedNs = t0 + 5_000_000_000L;
        app.lm.activeListener.onLocationChanged(new Location(t0 + 5_000_000_000L, true, 120f));
        check(BatteryLink.posted.size() == 4, "coarse fallback after 3s hold must be accepted");

        LocationLink.stop(app);
        check(app.lm.activeListener == null && app.lm.registered.isEmpty(), "stop must remove updates");

        // Demand drop while in foreground removes updates immediately; demand while stopped stays inactive.
        LocationLink.start(app);
        check(app.lm.registered.equals(Arrays.asList(LocationManager.FUSED_PROVIDER)),
                "re-entering foreground while demanded must re-register");
        // A retired PanelLink delivering a late positive update and cleanup after a replacement
        // attaches must neither reclaim ownership nor clear the replacement's demand.
        Object link2 = new Object();
        LocationLink.attach(app, link2);
        LocationLink.setDemand(app, link2, LocationLink.DEMAND_BALANCED);
        LocationLink.setDemand(app, link1, LocationLink.DEMAND_HIGH);
        LocationLink.setDemand(app, link1, LocationLink.DEMAND_OFF);
        check(app.lm.registered.equals(Arrays.asList(LocationManager.FUSED_PROVIDER)),
                "retired owner positive update and cleanup must not affect replacement owner's demand");
        check(app.lm.qualities.equals(Arrays.asList(LocationRequest.QUALITY_BALANCED_POWER_ACCURACY)),
                "stepping down to balanced must downgrade quality and ignore retired owner");
        LocationLink.setDemand(app, link2, LocationLink.DEMAND_OFF);
        check(app.lm.activeListener == null && app.lm.registered.isEmpty(),
                "clearing demand by current owner must remove updates");
        LocationLink.stop(app);
        LocationLink.setDemand(app, link2, LocationLink.DEMAND_HIGH);
        check(app.lm.activeListener == null && app.lm.registered.isEmpty(),
                "demand while stopped must not register background listeners");

        // Route changes while stopped must not register background listeners.
        CarPlay.active = new CarPlay.Link();
        LocationLink.onCarPlayRouteChanged();
        check(app.lm.activeListener == null && app.lm.registered.isEmpty(),
                "route change while stopped must stay inactive");

        // Android 11 (SDK 30) fallback uses GPS + NETWORK both outside and during CarPlay.
        android.os.Build.VERSION.SDK_INT = 30;
        CarPlay.active = null;
        LocationLink.start(app);
        check(app.lm.registered.equals(Arrays.asList(LocationManager.GPS_PROVIDER, LocationManager.NETWORK_PROVIDER)),
                "Android 11 normal mode must use GPS + NETWORK: " + app.lm.registered);
        CarPlay.active = new CarPlay.Link();
        LocationLink.onCarPlayRouteChanged();
        check(app.lm.registered.equals(Arrays.asList(LocationManager.GPS_PROVIDER, LocationManager.NETWORK_PROVIDER)),
                "Android 11 CarPlay mode must stay on GPS + NETWORK: " + app.lm.registered);
        LocationLink.stop(app);
        check(app.lm.activeListener == null && app.lm.registered.isEmpty(), "Android 11 stop must remove updates");

        // CarPlay with fine permission: if GPS succeeds and FUSED fails, NETWORK fallback must still register.
        android.os.Build.VERSION.SDK_INT = 36;
        app.fineGranted = true;
        app.coarseGranted = true;
        app.lm.failSecurity.clear();
        app.lm.lastKnown.clear();
        app.lm.failSecurity.add(LocationManager.FUSED_PROVIDER);
        CarPlay.active = new CarPlay.Link();
        BatteryLink.posted.clear();
        LocationLink.start(app);
        check(app.lm.registered.equals(Arrays.asList(LocationManager.GPS_PROVIDER, LocationManager.NETWORK_PROVIDER)),
                "CarPlay must fall back to NETWORK when FUSED fails even if GPS succeeded: " + app.lm.registered);
        LocationLink.stop(app);

        // Coarse-only permission with FUSED failing: NETWORK registers, GPS SecurityException is isolated,
        // and the earlier cached fix from NETWORK is preserved.
        app.fineGranted = false;
        app.coarseGranted = true;
        app.lm.failSecurity.clear();
        app.lm.failSecurity.add(LocationManager.FUSED_PROVIDER);
        app.lm.failSecurity.add(LocationManager.GPS_PROVIDER);
        Location cachedNet = new Location(t0 + 10_000_000_000L, true, 500f);
        app.lm.lastKnown.put(LocationManager.NETWORK_PROVIDER, cachedNet);
        CarPlay.active = null;
        BatteryLink.posted.clear();
        LocationLink.start(app);
        check(app.lm.registered.equals(Arrays.asList(LocationManager.NETWORK_PROVIDER)),
                "coarse-only fallback must keep NETWORK when FUSED and GPS fail: " + app.lm.registered);
        check(app.lm.qualities.equals(Arrays.asList(LocationRequest.QUALITY_BALANCED_POWER_ACCURACY)),
                "coarse-only permission must stay BALANCED even on high demand: " + app.lm.qualities);
        check(BatteryLink.posted.size() == 1,
                "cached NETWORK fix must be posted when a later provider throws");
        LocationLink.stop(app);

        // CarPlay with coarse-only permission: FUSED succeeds without requiring GPS.
        app.lm.failSecurity.clear();
        app.lm.lastKnown.clear();
        CarPlay.active = new CarPlay.Link();
        LocationLink.start(app);
        check(app.lm.registered.equals(Arrays.asList(LocationManager.FUSED_PROVIDER)),
                "CarPlay coarse-only mode must register FUSED: " + app.lm.registered);
        LocationLink.stop(app);

        // CarPlay with coarse-only permission and FUSED failing: falls back to NETWORK (GPS isolated).
        app.lm.failSecurity.add(LocationManager.FUSED_PROVIDER);
        app.lm.failSecurity.add(LocationManager.GPS_PROVIDER);
        LocationLink.start(app);
        check(app.lm.registered.equals(Arrays.asList(LocationManager.NETWORK_PROVIDER)),
                "CarPlay coarse-only fallback must register NETWORK when FUSED fails: " + app.lm.registered);
        LocationLink.stop(app);
        LocationLink.setDemand(app, link2, LocationLink.DEMAND_OFF);
        System.out.println("LocationFilterTest: ok");
    }
}
"""


class LocationLinkTest(unittest.TestCase):
    def test_fix_filter(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            interfaces = {"LocationListener"}
            base = {"Activity": " extends android.content.Context"}
            for qualified, body in STUBS.items():
                package, name = qualified.rsplit(".", 1)
                kind = "interface" if name in interfaces else "class"
                (folder / (name + ".java")).write_text(
                    f"package {package}; public {kind} {name}{base.get(name, '')} {{{body}}}\n")
            (folder / "LocationFilterTest.java").write_text(DRIVER)
            subprocess.run(["javac", "--release", "8", "-Xlint:-options", "-d", tmp,
                            *folder.glob("*.java"),
                            PANEL / "LocationLink.java",
                            PANEL / "LocationProviders.java"], check=True)
            subprocess.run(["java", "-cp", tmp, "dev.idroid.panel.LocationFilterTest"], check=True, timeout=15)
