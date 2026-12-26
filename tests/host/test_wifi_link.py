# SPDX-License-Identifier: GPL-3.0-or-later
"""Replay late Android callbacks and inspect WifiLink's real packets on an in-memory socket."""

from pathlib import Path
import subprocess
import tempfile
import unittest

from test_network_dns import PANEL, STUBS as NETWORK_STUBS


STUBS = dict(NETWORK_STUBS)
del STUBS["dev.idroid.panel.WifiLink"]
STUBS.update({
    "dev.idroid.panel.CarPlay": """
        static class Link {
            final android.net.Network network = new android.net.Network();
            String ssid;
            android.net.NetworkCapabilities caps;
            android.net.LinkProperties props;
            byte[] peer;
            int session;
        }
        static volatile Link display;
        static Link route() { return display; }
        static volatile int pending;
        static int requestSession() { return pending; }
        static void approve(int generation) {}
        static void leave(int generation) {}
        static void stop() { display = null; }
    """,
    "android.os.Build": "public static class VERSION { public static final int SDK_INT = 36; }",
    "android.os.SystemClock": """
        public static volatile long elapsed = 1_000L;
        public static long elapsedRealtime() { return elapsed; }
    """,
    "android.Manifest": """
        public static class permission {
            public static final String ACCESS_FINE_LOCATION = "fine";
            public static final String ACCESS_BACKGROUND_LOCATION = "background";
        }
    """,
    "android.content.pm.PackageManager": "public static final int PERMISSION_GRANTED=0;",
    "android.content.ContentResolver": "",
    "android.provider.Settings": """
        public static class Secure {
            public static final String LOCATION_MODE = "location_mode";
            public static final int LOCATION_MODE_OFF = 0;
            public static volatile int locationMode = 3;
            public static int getInt(android.content.ContentResolver cr, String name, int def) {
                return LOCATION_MODE.equals(name) ? locationMode : def;
            }
        }
    """,
    "android.app.AppOpsManager": """
        public static final String OPSTR_FINE_LOCATION = "android:fine_location";
        public static final int MODE_ALLOWED = 0;
        public static final int MODE_IGNORED = 1;
        public static final int MODE_ERRORED = 2;
        public static final int MODE_FOREGROUND = 4;
        public volatile int mode = MODE_ALLOWED;
        public int unsafeCheckOpNoThrow(String op, int uid, String pkg) { return mode; }
        public int checkOpNoThrow(String op, int uid, String pkg) { return mode; }
    """,
    "android.app.ActivityManager": """
        public static class RunningAppProcessInfo {
            public static final int IMPORTANCE_FOREGROUND = 100;
            public static final int IMPORTANCE_FOREGROUND_SERVICE = 125;
            public int importance;
        }
        public static volatile int importance = RunningAppProcessInfo.IMPORTANCE_FOREGROUND;
        public static void getMyMemoryState(RunningAppProcessInfo outState) { outState.importance = importance; }
    """,
    "android.location.LocationManager": """
        public volatile boolean enabled = true;
        public boolean isLocationEnabled() { return enabled; }
    """,
    "android.content.Context": """
        public volatile boolean fine;
        public volatile boolean background;
        public int checkSelfPermission(String permission) {
            if (android.Manifest.permission.ACCESS_FINE_LOCATION.equals(permission)) return fine ? 0 : -1;
            if (android.Manifest.permission.ACCESS_BACKGROUND_LOCATION.equals(permission)) return background ? 0 : -1;
            return -1;
        }
        public final android.location.LocationManager location = new android.location.LocationManager();
        public final android.app.AppOpsManager ops = new android.app.AppOpsManager();
        public final android.content.ContentResolver resolver = new android.content.ContentResolver();
        public static final int RECEIVER_NOT_EXPORTED = 4;
        public final android.net.ConnectivityManager cm = new android.net.ConnectivityManager();
        public final android.net.wifi.WifiManager wm = new android.net.wifi.WifiManager();
        public BroadcastReceiver receiver;
        public Context getApplicationContext() { return this; }
        public String getPackageName() { return "dev.idroid.panel"; }
        public android.content.ContentResolver getContentResolver() { return resolver; }
        public <T> T getSystemService(Class<T> type) {
            if (type.isInstance(location)) return type.cast(location);
            if (type.isInstance(ops)) return type.cast(ops);
            return type.cast(type.isInstance(cm) ? cm : wm);
        }
        public void registerReceiver(BroadcastReceiver r, IntentFilter f, int... flags) { receiver = r; }
        public void unregisterReceiver(BroadcastReceiver r) { if (receiver == r) receiver = null; }
    """,
    "android.content.BroadcastReceiver": "public void onReceive(Context c, Intent i) {}",
    "android.content.Intent": 'public String getAction() { return "scan"; }',
    "android.content.IntentFilter": "public void addAction(String action) {}",
    "android.net.NetworkRequest": """
        public static class Builder {
            public Builder addTransportType(int t) { return this; }
            public Builder addCapability(int c) { return this; }
            public NetworkRequest build() { return new NetworkRequest(); }
        }
    """,
    "android.net.NetworkCapabilities": """
        public static final int TRANSPORT_WIFI=1, NET_CAPABILITY_NOT_VPN=15, NET_CAPABILITY_VALIDATED=16;
        public boolean hasTransport(int t) { return t == TRANSPORT_WIFI; }
        public boolean hasCapability(int c) { return true; }
        public TransportInfo info;
        public TransportInfo getTransportInfo() { return info; }
    """,
    "android.net.TransportInfo": "",
    "android.net.ConnectivityManager": """
        public Network active;
        public NetworkCallback callback;
        public Runnable duringRegister, duringSeed;
        public final java.util.Set<NetworkCallback> registered =
                java.util.Collections.synchronizedSet(new java.util.HashSet<>());
        public static class NetworkCallback {
            public static final int FLAG_INCLUDE_LOCATION_INFO = 1;
            public NetworkCallback(int... flags) {}
            public void onAvailable(Network n) {}
            public void onCapabilitiesChanged(Network n, NetworkCapabilities c) {}
            public void onLinkPropertiesChanged(Network n, LinkProperties p) {}
            public void onLost(Network n) {}
        }
        public void registerNetworkCallback(NetworkRequest r, NetworkCallback c) {
            registered.add(c);
            callback = c;
            Runnable hook = duringRegister; duringRegister = null;
            if (hook != null) hook.run();
        }
        public void unregisterNetworkCallback(NetworkCallback c) {
            if (!registered.remove(c)) throw new AssertionError("duplicate unregister");
            if (callback == c) callback = null;
        }
        public Network getActiveNetwork() { return active; }
        public NetworkCapabilities getNetworkCapabilities(Network n) { return new NetworkCapabilities(); }
        public LinkProperties getLinkProperties(Network n) {
            Runnable hook = duringSeed; duringSeed = null;
            if (hook != null) hook.run();
            return new LinkProperties();
        }
    """,
    "android.net.wifi.WifiManager": """
        public static final String SCAN_RESULTS_AVAILABLE_ACTION="scan", WIFI_STATE_CHANGED_ACTION="state",
            RSSI_CHANGED_ACTION="signal", NETWORK_STATE_CHANGED_ACTION="network";
        public boolean isWifiEnabled() { return true; }
        public volatile boolean startScanResult = true;
        public volatile boolean throwOnStartScan;
        public volatile boolean throwOnGetScanResults;
        public final java.util.concurrent.atomic.AtomicInteger startScanCalls =
                new java.util.concurrent.atomic.AtomicInteger();
        public final java.util.concurrent.atomic.AtomicInteger scanCalls =
                new java.util.concurrent.atomic.AtomicInteger();
        public boolean startScan() {
            startScanCalls.incrementAndGet();
            if (throwOnStartScan) throw new SecurityException("denied startScan");
            return startScanResult;
        }
        public Runnable duringInfo, duringScan;
        public WifiInfo connectionInfo;
        public int level;
        public WifiInfo getConnectionInfo() {
            Runnable r = duringInfo; duringInfo = null;
            if (r != null) r.run();
            return connectionInfo;
        }
        public java.util.List<ScanResult> getScanResults() {
            scanCalls.incrementAndGet();
            if (throwOnGetScanResults) throw new SecurityException("denied getScanResults");
            ScanResult result = new ScanResult(); result.level = level;
            Runnable r = duringScan; duringScan = null;
            if (r != null) r.run();
            return java.util.Collections.singletonList(result);
        }
    """,
    "android.net.wifi.WifiInfo": """
        public static final int SECURITY_TYPE_OPEN=0, SECURITY_TYPE_WEP=1, SECURITY_TYPE_PSK=2,
            SECURITY_TYPE_SAE=3, SECURITY_TYPE_EAP=4, SECURITY_TYPE_OWE=5, SECURITY_TYPE_PASSPOINT_R1_R2=6,
            SECURITY_TYPE_PASSPOINT_R3=7, SECURITY_TYPE_EAP_WPA3_ENTERPRISE=8,
            SECURITY_TYPE_EAP_WPA3_ENTERPRISE_192_BIT=9;
        public int getCurrentSecurityType() { return 0; }
        public int getRssi() { return 0; }
        public int getFrequency() { return 0; }
        public int getTxLinkSpeedMbps() { return 0; }
        public int getLinkSpeed() { return 0; }
        public String ssid, bssid;
        public String getSSID() { return ssid; }
        public String getBSSID() { return bssid; }
    """,
    "android.net.wifi.ScanResult": """
        public int frequency = 5180, level;
        public String SSID = "test", BSSID, capabilities;
        public static class InformationElement {
            public int getId() { return 0; }
            public int getIdExt() { return 0; }
            public java.nio.ByteBuffer getBytes() { return null; }
        }
        public java.util.List<InformationElement> getInformationElements() { return null; }
    """,
    "android.net.LocalSocketAddress": """
        public enum Namespace { FILESYSTEM }
        public LocalSocketAddress(String path, Namespace n) {}
    """,
    "android.net.LocalSocket": """
        public static final java.util.concurrent.BlockingQueue<LocalSocket> opened =
                new java.util.concurrent.LinkedBlockingQueue<>();
        public final java.util.concurrent.BlockingQueue<byte[]> packets =
                new java.util.concurrent.LinkedBlockingQueue<>();
        public final java.util.concurrent.BlockingQueue<byte[]> inbound =
                new java.util.concurrent.LinkedBlockingQueue<>();
        private final java.util.concurrent.CountDownLatch closed = new java.util.concurrent.CountDownLatch(1);
        public void connect(LocalSocketAddress a) throws java.io.IOException { opened.add(this); }
        public LocalSocket getPeerCredentials() { return this; }
        public int getUid() { return 42; }
        public void close() throws java.io.IOException { closed.countDown(); inbound.add(new byte[0]); }
        public java.io.InputStream getInputStream() {
            return new java.io.InputStream() {
                private byte[] cur;
                private int pos;
                public int read() {
                    byte[] b = new byte[1];
                    int n = read(b, 0, 1);
                    return n < 0 ? -1 : (b[0] & 0xff);
                }
                public int read(byte[] dst, int off, int len) {
                    if (cur == null || pos >= cur.length) {
                        try {
                            cur = inbound.take();
                            pos = 0;
                        } catch (InterruptedException e) {
                            return -1;
                        }
                        if (cur.length == 0) return -1;
                    }
                    int n = Math.min(len, cur.length - pos);
                    System.arraycopy(cur, pos, dst, off, n);
                    pos += n;
                    return n;
                }
            };
        }
        public java.io.OutputStream getOutputStream() {
            return new java.io.OutputStream() {
                public void write(int b) { throw new AssertionError(); }
                public void write(byte[] packet) { packets.add(packet); }
            };
        }
    """,
    "android.os.Process": "public static int myUid() { return 42; }",
    "dev.idroid.panel.Kernel": "static java.io.File home(android.content.Context c) { return new java.io.File(\".\"); }",
    "dev.idroid.panel.Device": """
        static Device current(android.content.Context c) { return new Device(); }
        boolean ios() { return false; }
    """,
    "dev.idroid.panel.HostPrivilege": """
        static void onWifiLinkStarted(android.content.Context c) {}
        static void onWifiLinkStopped() {}
        static boolean isAvailable() { return false; }
        static boolean startWifiScan() { throw new AssertionError(); }
        static android.net.wifi.WifiInfo getPrivilegedConnectionInfo() { throw new AssertionError(); }
        static java.util.List<android.net.wifi.ScanResult> getPrivilegedWifiScanResults() { throw new AssertionError(); }
    """,
})

DRIVER = r"""package dev.idroid.panel;
import android.content.*;
import android.net.*;
import android.net.wifi.WifiInfo;
import java.nio.*;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.concurrent.*;

public class WifiReplay {
    static Context app = new Context();
    static Network wifi = new Network();

    static <T> T take(BlockingQueue<T> q) throws Exception {
        T next = q.poll(5, TimeUnit.SECONDS);
        if (next == null) throw new AssertionError("missing socket or packet");
        return next;
    }

    static ByteBuffer report(LocalSocket s, boolean associated) throws Exception {
        ByteBuffer b = ByteBuffer.wrap(take(s.packets)).order(ByteOrder.LITTLE_ENDIAN);
        if (b.remaining() != 88 || b.getInt(0) != 0x46574449 || b.getInt(8) != (associated ? 1 : 0))
            throw new AssertionError("wrong Wi-Fi association, expected " + associated);
        return b;
    }

    static LocalSocket snapshot(boolean associated) throws Exception {
        LocalSocket s = take(LocalSocket.opened);
        report(s, associated);
        ByteBuffer b = ByteBuffer.wrap(take(s.packets)).order(ByteOrder.LITTLE_ENDIAN);
        if (b.getInt(0) != 0x53574449 || b.getInt(8) != 1 || b.getInt(12) != app.wm.level)
            throw new AssertionError("wrong scan table");
        return s;
    }

    static void identity(LocalSocket socket, String ssid, byte[] bssid) throws Exception {
        ByteBuffer b = report(socket, true);
        byte[] name = ssid.getBytes(StandardCharsets.UTF_8);
        // Check all 32 bytes so a shorter placeholder cannot leave a
        // suffix of the original SSID on the wire.
        if (b.getInt(36) != name.length ||
                !Arrays.equals(Arrays.copyOfRange(b.array(), 40, 72), Arrays.copyOf(name, 32)))
            throw new AssertionError("wrong display SSID or padding");
        if (!Arrays.equals(Arrays.copyOfRange(b.array(), 72, 78), bssid))
            throw new AssertionError("wrong display BSSID");
    }

    static void displayPrivacy(boolean cached, boolean locationOff, boolean reconnect) throws Exception {
        byte[] fallback = {2, (byte) 0xd2, 0x7a, 0, 0, 2};
        byte[] address = {2, 0x11, 0x22, 0x33, 0x44, 0x55};
        CarPlay.Link display = new CarPlay.Link();
        display.ssid = "synthetic-handoff-name";
        display.caps = new NetworkCapabilities();
        display.props = new LinkProperties();
        display.peer = new byte[]{(byte) 192, 0, 2, 7};
        display.session = 17;
        String name = "synthetic-display-name";
        if (cached) {
            WifiInfo info = new WifiInfo();
            info.ssid = "\"" + name + "\"";
            info.bssid = "02:11:22:33:44:55";
            display.caps.info = info;
        }
        CarPlay.display = display;
        app.fine = true;
        app.wm.duringInfo = () -> { throw new AssertionError("queried the default Wi-Fi network"); };
        WifiLink.start(app);
        LocalSocket s = take(LocalSocket.opened);
        identity(s, cached ? name : display.ssid, cached ? address : fallback);
        take(s.packets); // initial scan table

        // No capabilities callback: the old WifiInfo is still readable.
        if (locationOff) app.location.enabled = false;
        else app.fine = false;
        if (reconnect) {
            s.close(); // the very first replay must be safe without an explicit refresh
            s = take(LocalSocket.opened);
        } else {
            WifiLink.refresh();
        }
        identity(s, "Android Wi-Fi", fallback);
    }

    static void await(CountDownLatch latch) {
        try {
            if (!latch.await(5, TimeUnit.SECONDS)) throw new AssertionError("blocked lifecycle");
        } catch (InterruptedException e) {
            throw new AssertionError(e);
        }
    }

    // Let stop and a second start complete before the first registration returns.
    static void restartDuringRegistration() throws Exception {
        CountDownLatch entering = new CountDownLatch(1);
        CountDownLatch resume = new CountDownLatch(1);
        app.cm.duringRegister = () -> { entering.countDown(); await(resume); };
        FutureTask<Void> first = new FutureTask<>(() -> { WifiLink.start(app); return null; });
        new Thread(first).start();
        try {
            await(entering);
            WifiLink.stop();
            WifiLink.start(app);
            snapshot(true);
        } finally {
            resume.countDown();
            first.get(5, TimeUnit.SECONDS);
        }
        if (app.cm.registered.size() != 1 || !app.cm.registered.contains(app.cm.callback))
            throw new AssertionError("leaked or removed the wrong callback");
    }

    // The callback has started but has not supplied anything yet. The initial
    // network query should still reach the guest while the callback is blocked.
    static void seedDuringAvailable() throws Exception {
        CountDownLatch querying = new CountDownLatch(1);
        CountDownLatch resume = new CountDownLatch(1);
        FutureTask<Void> callback = new FutureTask<>(() -> {
            app.cm.callback.onAvailable(wifi);
            return null;
        });
        app.cm.duringRegister = () -> {
            app.cm.duringSeed = () -> { querying.countDown(); await(resume); };
            new Thread(callback).start();
            await(querying);
        };
        LocalSocket s;
        try {
            WifiLink.start(app);
            s = snapshot(true);
        } finally {
            resume.countDown();
            callback.get(5, TimeUnit.SECONDS);
        }
        report(s, true);
    }

    static ByteBuffer scanPacket(LocalSocket s, int expectedCount) throws Exception {
        ByteBuffer b = ByteBuffer.wrap(take(s.packets)).order(ByteOrder.LITTLE_ENDIAN);
        if (b.getInt(0) != 0x53574449 || b.getInt(8) != expectedCount)
            throw new AssertionError("wrong scan count: expected " + expectedCount + " got " + b.getInt(8));
        if (expectedCount == 1 && b.getInt(12) != app.wm.level)
            throw new AssertionError("wrong scan signal level");
        return b;
    }

    static void sendCmdScan(LocalSocket s, int seq) {
        ByteBuffer cmd = ByteBuffer.allocate(16).order(ByteOrder.LITTLE_ENDIAN);
        cmd.putInt(0x43574449); // 'IDWC'
        cmd.putInt(seq);
        cmd.putInt(1); // CMD_SCAN
        cmd.putInt(0);
        s.inbound.add(cmd.array());
    }

    static void checkCounts(int startExpected, int scanExpected, String label) {
        int startGot = app.wm.startScanCalls.get();
        int scanGot = app.wm.scanCalls.get();
        if (startGot != startExpected || scanGot != scanExpected)
            throw new AssertionError(label + ": expected startScan=" + startExpected + " getScanResults="
                    + scanExpected + ", got startScan=" + startGot + " getScanResults=" + scanGot);
    }

    static void scanGate() throws Exception {
        // Foreground-only grant while running as a non-location foreground service (e.g. Dozing).
        app.fine = true;
        app.background = false;
        app.ops.mode = android.app.AppOpsManager.MODE_ALLOWED;
        android.app.ActivityManager.importance =
                android.app.ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND_SERVICE;
        android.os.SystemClock.elapsed = 1_000L;
        WifiLink.start(app);
        LocalSocket s = take(LocalSocket.opened);
        report(s, true);
        scanPacket(s, 0);
        checkCounts(0, 0, "background startup suppressed");

        sendCmdScan(s, 1);
        scanPacket(s, 0);
        checkCounts(0, 0, "background CMD_SCAN suppressed");

        // Returning to foreground immediately permits scans again (no backoff was armed).
        android.app.ActivityManager.importance =
                android.app.ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND;
        sendCmdScan(s, 2);
        scanPacket(s, 1);
        checkCounts(1, 1, "foreground recovery permits scan");

        // Ordinary throttling (startScan returns false) still reads cached scan results.
        app.wm.startScanResult = false;
        sendCmdScan(s, 3);
        scanPacket(s, 1);
        checkCounts(2, 2, "throttled startScan keeps cached getScanResults");
        app.wm.startScanResult = true;

        // AppOps MODE_IGNORED blocks scans even while foreground.
        app.ops.mode = android.app.AppOpsManager.MODE_IGNORED;
        sendCmdScan(s, 4);
        scanPacket(s, 0);
        checkCounts(2, 2, "MODE_IGNORED suppresses scans");

        // AppOps MODE_FOREGROUND blocks scans when not foreground, even with background permission.
        app.ops.mode = android.app.AppOpsManager.MODE_FOREGROUND;
        app.background = true;
        android.app.ActivityManager.importance =
                android.app.ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND_SERVICE;
        sendCmdScan(s, 5);
        scanPacket(s, 0);
        checkCounts(2, 2, "MODE_FOREGROUND in fg-service suppresses scans");

        // Restore foreground and verify SecurityException triggers a 30s monotonic cooldown
        // without immediately calling getScanResults().
        app.ops.mode = android.app.AppOpsManager.MODE_ALLOWED;
        app.background = false;
        android.app.ActivityManager.importance =
                android.app.ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND;
        app.wm.throwOnStartScan = true;
        sendCmdScan(s, 6);
        scanPacket(s, 0);
        checkCounts(3, 2, "startScan SecurityException skips getScanResults");

        // Both CMD_SCAN and broadcast stay suppressed during the 30s cooldown.
        android.os.SystemClock.elapsed += 29_000L;
        app.wm.throwOnStartScan = false;
        sendCmdScan(s, 7);
        scanPacket(s, 0);
        app.receiver.onReceive(app, new Intent());
        scanPacket(s, 0);
        checkCounts(3, 2, "cooldown suppresses retries at 29s");

        // Once 30s elapses, scans resume and succeed.
        android.os.SystemClock.elapsed += 1_000L;
        sendCmdScan(s, 8);
        scanPacket(s, 1);
        checkCounts(4, 3, "cooldown expires at 30s");

        // Without location permission, platform calls stay suppressed and emit empty IDWS packets.
        app.fine = false;
        sendCmdScan(s, 9);
        scanPacket(s, 0);
        checkCounts(4, 3, "revoked permission suppresses scans");
    }

    static void legacyLocationCheck() throws Exception {
        // Compiled against SDK_INT = 27 without LocationManager.isLocationEnabled().
        app.fine = true;
        android.provider.Settings.Secure.locationMode = 0;
        WifiLink.start(app);
        LocalSocket s = take(LocalSocket.opened);
        report(s, true);
        scanPacket(s, 0);
        checkCounts(0, 0, "API 27 location mode off suppresses scans");

        android.provider.Settings.Secure.locationMode = 3;
        sendCmdScan(s, 1);
        scanPacket(s, 1);
        checkCounts(1, 1, "API 27 location mode on permits scans");
    }

    public static void main(String[] args) throws Exception {
        app.cm.active = wifi;
        app.wm.level = -60;
        try {
            if (args.length == 1 && args[0].equals("scan-gate")) {
                scanGate();
                return;
            }
            if (args.length == 1 && args[0].equals("legacy-location")) {
                legacyLocationCheck();
                return;
            }
            if (args.length == 3) {
                displayPrivacy(args[0].equals("cached"), args[1].equals("location"), args[2].equals("reconnect"));
                return;
            }
            app.fine = true;
            WifiLink.start(app);
            snapshot(true);
            ConnectivityManager.NetworkCallback old = app.cm.callback;
            WifiLink.stop();
            app.wm.level = -40;
            WifiLink.start(app);
            LocalSocket s = snapshot(true);
            CarPlay.pending = 1234;
            WifiLink.refresh();
            ByteBuffer pending = report(s, true);
            if (pending.getInt(80) != 0 || pending.getInt(84) != 1234)
                throw new AssertionError("pending request must carry its generation without a peer");
            CarPlay.pending = 0;
            WifiLink.refresh();
            if (report(s, true).getLong(80) != 0)
                throw new AssertionError("cancelled request still on the wire");
            old.onLost(wifi);
            WifiLink.refresh();
            report(s, true);
            app.wm.duringInfo = () -> { throw new AssertionError("queried WifiInfo while unassociated"); };
            app.cm.callback.onLost(wifi);
            ByteBuffer idle = report(s, false);
            if (!Arrays.equals(Arrays.copyOfRange(idle.array(), 72, 78), new byte[6]))
                throw new AssertionError("idle report must zero BSSID");
            old.onAvailable(wifi);
            old.onCapabilitiesChanged(wifi, new NetworkCapabilities());
            old.onLinkPropertiesChanged(wifi, new LinkProperties());
            WifiLink.refresh();
            ByteBuffer stillIdle = report(s, false);
            if (!Arrays.equals(Arrays.copyOfRange(stillIdle.array(), 72, 78), new byte[6]))
                throw new AssertionError("idle refresh must zero BSSID");
            app.wm.duringInfo = null;

            // Associated networks reporting 00:00:00:00:00:00 must keep six zero bytes
            // as the kernel's unknown-BSSID sentinel rather than falling back to FALLBACK_BSSID.
            WifiInfo zeroBssid = new WifiInfo();
            zeroBssid.ssid = "\"zero-bssid-ap\"";
            zeroBssid.bssid = "00:00:00:00:00:00";
            app.wm.connectionInfo = zeroBssid;
            app.cm.callback.onAvailable(wifi);
            ByteBuffer assocZero = report(s, true);
            if (!Arrays.equals(Arrays.copyOfRange(assocZero.array(), 72, 78), new byte[6]))
                throw new AssertionError("associated all-zero BSSID must stay all-zero sentinel");
            app.wm.connectionInfo = null;

            // Finish a query after another callback has published a newer snapshot.
            app.wm.duringInfo = () -> app.cm.callback.onLost(wifi);
            WifiLink.refresh();
            app.wm.duringScan = () -> {
                app.wm.level = -30;
                app.receiver.onReceive(app, new Intent());
            };
            app.receiver.onReceive(app, new Intent());
            s.close(); // the reconnect must replay the latest report and scan table
            snapshot(false);
            WifiLink.stop();
            // A loss during the initial lookup must win over the stale seed.
            app.cm.duringSeed = () -> app.cm.callback.onLost(wifi);
            WifiLink.start(app);
            snapshot(false);
            WifiLink.stop();
            seedDuringAvailable();
            WifiLink.stop();
            restartDuringRegistration();
        } finally {
            WifiLink.stop();
        }
        if (!app.cm.registered.isEmpty() || app.receiver != null) throw new AssertionError("leaked registration");
    }
}
"""


class WifiLinkTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        folder = Path(tmp.name)
        for qualified, body in STUBS.items():
            package, name = qualified.rsplit(".", 1)
            base = " extends android.net.TransportInfo" if name == "WifiInfo" else ""
            (folder / (name + ".java")).write_text(f"package {package}; public class {name}{base} {{{body}}}\n")
        (folder / "WifiReplay.java").write_text(DRIVER)
        sources = [PANEL / name for name in ("WifiLink.java", "WifiScanGate.java", "LocalSocketInput.java", "BootWait.java")]
        subprocess.run(["javac", "--release", "8", "-Xlint:-options", "-d", tmp.name,
                        *folder.glob("*.java"), *sources], check=True)
        cls.replay = ["java", "-cp", tmp.name, "dev.idroid.panel.WifiReplay"]

    def test_session_callbacks(self):
        subprocess.run(self.replay, check=True, timeout=20)

    def test_scan_gate(self):
        subprocess.run([*self.replay, "scan-gate"], check=True, timeout=20)

    def test_legacy_api27_location_check(self):
        # Compile against SDK_INT = 27, then swap in a LocationManager without
        # isLocationEnabled() at runtime to prove API 26-27 avoids NoSuchMethodError.
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            stubs = dict(STUBS)
            stubs["android.os.Build"] = "public static class VERSION { public static final int SDK_INT = 27; }"
            for qualified, body in stubs.items():
                package, name = qualified.rsplit(".", 1)
                base = " extends android.net.TransportInfo" if name == "WifiInfo" else ""
                (folder / (name + ".java")).write_text(f"package {package}; public class {name}{base} {{{body}}}\n")
            (folder / "WifiReplay.java").write_text(DRIVER)
            sources = [PANEL / name for name in ("WifiLink.java", "WifiScanGate.java", "LocalSocketInput.java", "BootWait.java")]
            subprocess.run(["javac", "--release", "8", "-Xlint:-options", "-d", tmp,
                            *folder.glob("*.java"), *sources], check=True)
            runtime_stub = folder / "runtime_stub"
            runtime_stub.mkdir()
            (runtime_stub / "LocationManager.java").write_text("package android.location; public class LocationManager {}\n")
            subprocess.run(["javac", "--release", "8", "-Xlint:-options", "-d", str(runtime_stub),
                            str(runtime_stub / "LocationManager.java")], check=True)
            subprocess.run(["java", "-cp", f"{runtime_stub}:{tmp}", "dev.idroid.panel.WifiReplay", "legacy-location"],
                           check=True, timeout=20)

    def test_display_privacy(self):
        for source in ("cached", "handoff"):
            for revoked in ("permission", "location"):
                for action in ("refresh", "reconnect"):
                    with self.subTest(source=source, revoked=revoked, action=action):
                        subprocess.run([*self.replay, source, revoked, action], check=True, timeout=20)
