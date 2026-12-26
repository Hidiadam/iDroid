// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.Manifest;
import android.app.Activity;
import android.content.Context;
import android.content.pm.PackageManager;
import android.location.Location;
import android.location.LocationListener;
import android.location.LocationManager;
import android.location.LocationRequest;
import android.os.Build;
import android.os.Bundle;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/**
 * Where the phone is, for iOS's Location Services: Android's LocationManager (the fused
 * provider where there is one, else GPS and the network's) gives fixes, and each goes to
 * ikernel as an 'IDLC' record over the battery link (kernel/hostlink.h, kernel/sensors.h).
 * In iOS, idroid-location (guest/location) hands the latest to locationd as its simulated
 * location, which CLLocationManager in every app then reports.
 *
 * Only while iDroid is in front (onStart to onStop): no background location. The fixes go
 * nowhere but to this device's ikernel, and ikernel logs none of them.
 */
final class LocationLink {
    private static final String TAG = "iDroid";
    static final int MAGIC = 0x434c4449;          // 'IDLC'
    static final int REQUEST = 41;                // Activity.requestPermissions' code
    private static final long INTERVAL_MS = 1000;
    private static final long HIGH_ACCURACY_HOLD_NS = 3_000_000_000L;
    private static final float HIGH_ACCURACY_MAX_M = 25f;
    private static final float COARSE_REJECT_MIN_M = 60f;
    private static final String ASKED = "location-asked";  // the "panel" preferences' key
    private static final String WIFI_ASKED = "wifi-location-asked";

    static final int DEMAND_OFF = 0;
    static final int DEMAND_BALANCED = 1;
    static final int DEMAND_HIGH = 2;

    private static Context activeApp;
    private static LocationListener listener;
    private static boolean foreground;
    private static int demandLevel;
    private static Object demandOwner;
    private static boolean carPlayNavActive;
    private static boolean highAccuracyActive;
    private static long lastPreciseFixNs;

    private LocationLink() {}

    /**
     * Clamps future-dated fix timestamps against the current monotonic boot clock, matching
     * kernel/sensors.cpp so a bogus future timestamp cannot freeze the filter window.
     */
    static long clampFixTimeNs(long fixTimeNs, long nowNs) {
        return (nowNs > 0 && fixTimeNs > nowNs) ? nowNs : fixTimeNs;
    }

    /**
     * Rejects out-of-order older fixes (e.g. delayed Fused callbacks arriving behind a newer GNSS
     * fix) and suppresses coarse cell/Wi-Fi jumps (> 60 m) for 3 s after a fresh high-precision
     * fix (<= 25 m). Falls back immediately when GNSS goes dark in tunnels or underground garages.
     */
    static boolean shouldAcceptFix(boolean hasAccuracy, float accuracyM, long fixTimeNs, long lastHighAccNs) {
        if (lastHighAccNs <= 0 || fixTimeNs <= 0) return true;
        if (fixTimeNs < lastHighAccNs) return false;
        if (fixTimeNs - lastHighAccNs > HIGH_ACCURACY_HOLD_NS) return true;
        return hasAccuracy && accuracyM > 0f && accuracyM <= COARSE_REJECT_MIN_M;
    }

    private static boolean carPlayNavigationActive(Context c) {
        return Device.current(c) == Device.PHONE && CarPlay.route() != null;
    }

    /**
     * Asks for the permission once, at the first start where it is not granted: a no is
     * remembered here, and the user can still grant it later in Android's settings (start
     * checks the grant each time).
     */
    static void ask(Activity a) {
        if (granted(a)) return;
        android.content.SharedPreferences prefs = a.getSharedPreferences("panel", Context.MODE_PRIVATE);
        if (prefs.getBoolean(ASKED, false)) return;
        prefs.edit().putBoolean(ASKED, true).apply();
        a.requestPermissions(new String[] {Manifest.permission.ACCESS_FINE_LOCATION,
                Manifest.permission.ACCESS_COARSE_LOCATION}, REQUEST);
    }

    /**
     * Asks for the fine location permission WifiLink needs to read the connected network's
     * real SSID/BSSID. Kept separate from ask() so a denial for iOS location does not hide
     * the Wi-Fi name prompt on macOS.
     */
    static void askWifi(Activity a) {
        if (a.checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED)
            return;
        android.content.SharedPreferences prefs = a.getSharedPreferences("panel", Context.MODE_PRIVATE);
        if (prefs.getBoolean(WIFI_ASKED, false)) return;
        prefs.edit().putBoolean(WIFI_ASKED, true).apply();
        a.requestPermissions(new String[] {Manifest.permission.ACCESS_FINE_LOCATION,
                Manifest.permission.ACCESS_COARSE_LOCATION}, REQUEST);
    }

    static boolean granted(Context c) {
        return c.checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED
                || c.checkSelfPermission(Manifest.permission.ACCESS_COARSE_LOCATION) == PackageManager.PERMISSION_GRANTED;
    }

    /** Fixes from now on, where the permission is granted and the guest asks for location. */
    static synchronized void start(Context c) {
        activeApp = c.getApplicationContext();
        foreground = true;
        reconcileLocked(true);
    }

    /**
     * Binds location demand ownership to the newly connected PanelLink so neither late positive
     * messages nor cleanup from a retired reader can interfere with the replacement connection.
     */
    static synchronized void attach(Context c, Object owner) {
        if (c != null && activeApp == null) activeApp = c.getApplicationContext();
        if (demandOwner == owner) return;
        demandOwner = owner;
        if (demandLevel != DEMAND_OFF) {
            demandLevel = DEMAND_OFF;
            reconcileLocked(true);
        }
    }

    /**
     * Called when the guest reports its location demand tier (0 off, 1 balanced, 2 high).
     * Ignores both positive and negative updates from retired PanelLink readers.
     */
    static synchronized void setDemand(Context c, Object owner, int level) {
        if (c != null && activeApp == null) activeApp = c.getApplicationContext();
        if (owner != demandOwner) return;
        int clamped = level <= 0 ? DEMAND_OFF : (level >= DEMAND_HIGH ? DEMAND_HIGH : DEMAND_BALANCED);
        if (demandLevel == clamped) return;
        demandLevel = clamped;
        reconcileLocked(true);
    }

    private static void reconcileLocked(boolean resetFilter) {
        if (activeApp == null) return;
        boolean carPlayNav = carPlayNavigationActive(activeApp);
        boolean want = foreground && (demandLevel != DEMAND_OFF || carPlayNav) && granted(activeApp);
        if (!want) {
            removeUpdatesLocked(activeApp, true);
            return;
        }
        boolean wantHigh = carPlayNav || demandLevel >= DEMAND_HIGH;
        if (listener == null) {
            startInternal(activeApp, carPlayNav, wantHigh, resetFilter);
        } else if (carPlayNav != carPlayNavActive || wantHigh != highAccuracyActive) {
            removeUpdatesLocked(activeApp, false);
            startInternal(activeApp, carPlayNav, wantHigh, false);
        }
    }

    private static void removeUpdatesLocked(Context app, boolean resetFilter) {
        if (listener == null) return;
        LocationManager lm = app.getSystemService(LocationManager.class);
        if (lm != null) lm.removeUpdates(listener);
        listener = null;
        carPlayNavActive = false;
        highAccuracyActive = false;
        if (resetFilter) lastPreciseFixNs = 0;
    }

    private static void startInternal(Context c, boolean carPlayNav, boolean highAccuracy, boolean resetFilter) {
        if (listener != null || !granted(c)) return;
        Context app = c.getApplicationContext();
        LocationManager lm = app.getSystemService(LocationManager.class);
        if (lm == null) return;
        if (resetFilter) lastPreciseFixNs = 0;
        LocationListener l = new LocationListener() {
            @Override
            public void onLocationChanged(Location loc) {
                send(app, loc);
                syncProviders(app, this);
            }

            // (Abstract before Android 11: these three have no default there.)
            @Override
            public void onStatusChanged(String provider, int status, Bundle extras) {}

            @Override
            public void onProviderEnabled(String provider) {}

            @Override
            public void onProviderDisabled(String provider) {}
        };
        boolean fine = c.checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION)
                == PackageManager.PERMISSION_GRANTED;
        boolean hasFused = Build.VERSION.SDK_INT >= 31 && lm.hasProvider(LocationManager.FUSED_PROVIDER);
        java.util.List<String> available = lm.getAllProviders();
        boolean any = false;
        Location best = null;
        // During active CarPlay display streaming, pair direct GNSS (GPS_PROVIDER) for 1 Hz
        // speed/course updates with FUSED_PROVIDER fallback for tunnels and garages. If fine
        // permission is held and FUSED_PROVIDER fails or is missing during CarPlay, fall back
        // to NETWORK_PROVIDER even when GPS registration succeeded. Otherwise try fused first
        // when available (Android 12+), falling back to direct providers if registration fails.
        // Isolate per-provider errors so coarse-only users or a failing provider never drop
        // other working providers or an earlier last-known fix.
        boolean fusedOk = false;
        String[][] passes = carPlayNav
                ? new String[][] {
                    hasFused
                            ? (fine
                                    ? new String[] {LocationManager.GPS_PROVIDER, LocationManager.FUSED_PROVIDER}
                                    : new String[] {LocationManager.FUSED_PROVIDER})
                            : LocationProviders.direct(fine, Build.VERSION.SDK_INT),
                    hasFused
                            ? (fine
                                    ? new String[] {LocationManager.NETWORK_PROVIDER}
                                    : LocationProviders.direct(false, Build.VERSION.SDK_INT))
                            : new String[0],
                }
                : new String[][] {
                    LocationProviders.primary(hasFused, fine, Build.VERSION.SDK_INT),
                    LocationProviders.fallback(hasFused, fine, Build.VERSION.SDK_INT),
                };
        for (int pass = 0; pass < passes.length; pass++) {
            String[] providers = passes[pass];
            boolean runCarPlayFallback = pass > 0 && carPlayNav && hasFused && fine && !fusedOk;
            if ((any && !runCarPlayFallback) || providers.length == 0) continue;
            for (String p : providers) {
                if (available == null || !available.contains(p)) continue;
                try {
                    if (Build.VERSION.SDK_INT >= 31) {
                        int quality = (highAccuracy && fine)
                                ? LocationRequest.QUALITY_HIGH_ACCURACY
                                : LocationRequest.QUALITY_BALANCED_POWER_ACCURACY;
                        LocationRequest req = new LocationRequest.Builder(INTERVAL_MS)
                                .setMinUpdateIntervalMillis(INTERVAL_MS)
                                .setQuality(quality)
                                .build();
                        lm.requestLocationUpdates(p, req, app.getMainExecutor(), l);
                    } else {
                        lm.requestLocationUpdates(p, INTERVAL_MS, 0f, l, Looper.getMainLooper());
                    }
                    any = true;
                    if (LocationManager.FUSED_PROVIDER.equals(p)) fusedOk = true;
                    if (resetFilter) {
                        Location known = lm.getLastKnownLocation(p);
                        // The newest by when each was made (the clock the record carries, not the
                        // wall clock, which may have been set since).
                        if (known != null && (best == null || known.getElapsedRealtimeNanos() > best.getElapsedRealtimeNanos()))
                            best = known;
                    }
                } catch (SecurityException | IllegalArgumentException e) {
                    Log.w(TAG, "no location updates from " + p, e);
                }
            }
        }
        if (best != null) send(app, best);  // something at once, until the first fresh fix
        if (any) {
            activeApp = app;
            listener = l;
            carPlayNavActive = carPlayNav;
            highAccuracyActive = highAccuracy;
        }
    }

    /** Reconciles providers immediately when CarPlay publishes or clears its route. */
    static synchronized void onCarPlayRouteChanged() {
        reconcileLocked(false);
    }

    private static synchronized void syncProviders(Context app, LocationListener current) {
        if (listener != current) return;
        reconcileLocked(false);
    }

    static synchronized void stop(Context c) {
        foreground = false;
        Context app = activeApp != null ? activeApp : (c != null ? c.getApplicationContext() : null);
        if (app != null) removeUpdatesLocked(app, true);
    }

    private static void send(Context app, Location loc) {
        if (loc == null) return;
        long fixNs = clampFixTimeNs(loc.getElapsedRealtimeNanos(), SystemClock.elapsedRealtimeNanos());
        boolean hasAcc = loc.hasAccuracy() && loc.getAccuracy() > 0f;
        float acc = hasAcc ? loc.getAccuracy() : 65f;
        synchronized (LocationLink.class) {
            if (!shouldAcceptFix(hasAcc, acc, fixNs, lastPreciseFixNs)) return;
            if (hasAcc && acc <= HIGH_ACCURACY_MAX_M && fixNs > lastPreciseFixNs) {
                lastPreciseFixNs = fixNs;
            }
        }
        ByteBuffer b = ByteBuffer.allocate(48).order(ByteOrder.LITTLE_ENDIAN);
        b.putInt(MAGIC);
        b.putDouble(loc.getLatitude());
        b.putDouble(loc.getLongitude());
        b.putFloat(loc.hasAltitude() ? (float) loc.getAltitude() : Float.NaN);
        b.putFloat(acc);
        b.putFloat(Build.VERSION.SDK_INT >= 26 && loc.hasVerticalAccuracy() ? loc.getVerticalAccuracyMeters() : -1f);
        boolean hasSpeed = loc.hasSpeed();
        float rawSpeed = hasSpeed ? loc.getSpeed() : -1f;
        b.putFloat(MotionAxes.filterSpeed(hasSpeed, rawSpeed));
        b.putFloat(MotionAxes.filterCourse(loc.hasBearing(), loc.hasBearing() ? loc.getBearing() : -1f,
                hasSpeed, rawSpeed));
        // When the fix was made (CLOCK_BOOTTIME, ikernel's clock too): a last known fix, or
        // one replayed to a system booted later, keeps its true age.
        b.putLong(fixNs);
        BatteryLink.post(app, b.array());
    }
}
