# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify BluetoothCarPlay.Session reconnect listener, open gating, metadata validation, and one-shot handoff."""

from pathlib import Path
import subprocess
import tempfile
import unittest


PANEL = Path(__file__).resolve().parents[2] / "app/src/dev/idroid/panel"

STUBS = {
    "android.Manifest": """
        public static class permission {
            public static final String BLUETOOTH_PRIVILEGED = "bt_priv";
        }
    """,
    "android.content.Context": """
        public static final int RECEIVER_EXPORTED = 2;
        public android.content.BroadcastReceiver lastReceiver;
        public int registerCount, unregisterCount;
        public android.content.Intent registerReceiver(android.content.BroadcastReceiver r,
                android.content.IntentFilter f, String perm, android.os.Handler h, int flags) {
            lastReceiver = r;
            ++registerCount;
            return null;
        }
        public void unregisterReceiver(android.content.BroadcastReceiver r) {
            ++unregisterCount;
            if (lastReceiver == r) lastReceiver = null;
        }
    """,
    "android.app.Activity": """
        public boolean focused = true;
        public boolean hasWindowFocus() { return focused; }
    """,
    "android.content.BroadcastReceiver": """
        public abstract void onReceive(Context context, Intent intent);
    """,
    "android.content.Intent": """
        private final String action;
        public android.bluetooth.BluetoothDevice device;
        public int transport = 1;
        public boolean encEnabled;
        public int encStatus;
        public int keySize;
        public int adapterState = 12;
        public Intent(String action) { this.action = action; }
        public String getAction() { return action; }
        @SuppressWarnings("unchecked")
        public <T> T getParcelableExtra(String k) { return (T) device; }
        public int getIntExtra(String k, int def) {
            if ("transport".equals(k)) return transport;
            if ("encStatus".equals(k)) return encStatus;
            if ("keySize".equals(k)) return keySize;
            if ("state".equals(k)) return adapterState;
            return def;
        }
        public boolean getBooleanExtra(String k, boolean def) {
            return "encEnabled".equals(k) ? encEnabled : def;
        }
    """,
    "android.content.IntentFilter": """
        public IntentFilter(String action) {}
        public void addAction(String action) {}
    """,
    "android.bluetooth.BluetoothClass": "",
    "android.bluetooth.EncryptionStatus": """
        public int algorithm = 2;
        public int keySize = 16;
        public int getAlgorithm() { return algorithm; }
        public int getKeySize() { return keySize; }
    """,
    "android.bluetooth.BluetoothDevice": """
        public static final int BOND_BONDED = 12, TRANSPORT_AUTO = 0, TRANSPORT_BREDR = 1;
        public static final int ENCRYPTION_ALGORITHM_NONE = 0, ENCRYPTION_ALGORITHM_UNKNOWN = 1;
        public static final String ACTION_ENCRYPTION_CHANGE = "enc", ACTION_ACL_DISCONNECTED = "acl_disc";
        public static final String EXTRA_DEVICE = "dev", EXTRA_TRANSPORT = "transport";
        public static final String EXTRA_ENCRYPTION_ENABLED = "encEnabled", EXTRA_ENCRYPTION_STATUS = "encStatus", EXTRA_KEY_SIZE = "keySize";
        public final String addr;
        public int bondState = BOND_BONDED;
        public Object bredrBond = new Object();
        public EncryptionStatus encStatus = new EncryptionStatus();
        public BluetoothClass btClass = new BluetoothClass();
        public BluetoothDevice(String addr) { this.addr = addr; }
        public String getAddress() { return addr; }
        public String getName() { return "OEM"; }
        public int getBondState() { return bondState; }
        public Object getBondStatus(int transport) { return bredrBond; }
        public EncryptionStatus getEncryptionStatus(int transport) { return encStatus; }
        public BluetoothClass getBluetoothClass() { return btClass; }
        @Override public boolean equals(Object o) { return o instanceof BluetoothDevice && addr.equals(((BluetoothDevice) o).addr); }
        @Override public int hashCode() { return addr.hashCode(); }
    """,
    "android.bluetooth.BluetoothSocket": """
        public static final int TYPE_RFCOMM = 1;
        public final BluetoothDevice device;
        public volatile boolean connected = true;
        public volatile boolean closed;
        public java.io.InputStream in = new java.io.ByteArrayInputStream(new byte[0]);
        public java.io.OutputStream out = new java.io.ByteArrayOutputStream();
        public BluetoothSocket(BluetoothDevice d) { this.device = d; }
        public BluetoothDevice getRemoteDevice() { return device; }
        public boolean isConnected() { return connected && !closed; }
        public int getConnectionType() { return TYPE_RFCOMM; }
        public java.io.InputStream getInputStream() { return in; }
        public java.io.OutputStream getOutputStream() { return out; }
        @Override public void close() {
            closed = true;
            connected = false;
            try { if (in != null) in.close(); } catch (java.io.IOException ignored) {}
        }
    """,
    "android.bluetooth.BluetoothServerSocket": """
        public final java.util.concurrent.BlockingQueue<BluetoothSocket> queue = new java.util.concurrent.LinkedBlockingQueue<>();
        public volatile boolean closed;
        public final java.util.concurrent.CountDownLatch acceptEntered = new java.util.concurrent.CountDownLatch(1);
        public volatile java.util.concurrent.CountDownLatch delayCloseGate;
        public volatile java.util.concurrent.CountDownLatch acceptExited;
        public BluetoothSocket accept() throws java.io.IOException {
            acceptEntered.countDown();
            try {
                BluetoothSocket s = queue.take();
                if (closed || s.device == null) {
                    java.util.concurrent.CountDownLatch gate = delayCloseGate;
                    if (gate != null) gate.await();
                    throw new java.io.IOException("closed");
                }
                return s;
            } catch (InterruptedException e) {
                throw new java.io.IOException(e);
            } finally {
                if (closed) {
                    java.util.concurrent.CountDownLatch exited = acceptExited;
                    if (exited != null) exited.countDown();
                }
            }
        }
        @Override public void close() {
            closed = true;
            queue.offer(new BluetoothSocket(null));
        }
    """,
    "android.bluetooth.BluetoothAdapter": """
        public static final String ACTION_STATE_CHANGED = "state_changed", EXTRA_STATE = "state";
        public static final int STATE_OFF = 10, STATE_ON = 12;
        public boolean enabled = true;
        public volatile BluetoothServerSocket lastServer;
        public volatile int listenCount;
        public boolean isEnabled() { return enabled; }
        public BluetoothServerSocket listenUsingRfcommWithServiceRecord(String name, java.util.UUID uuid) {
            ++listenCount;
            lastServer = new BluetoothServerSocket();
            return lastServer;
        }
    """,
    "android.net.LocalSocket": """
        public java.io.FileDescriptor getFileDescriptor() { return new java.io.FileDescriptor(); }
        @Override public void close() {}
    """,
    "android.net.MacAddress": """
        private final byte[] bytes;
        private MacAddress(byte[] b) { this.bytes = b; }
        public static MacAddress fromString(String s) {
            String[] p = s.split(":");
            byte[] b = new byte[6];
            for (int i = 0; i < 6 && i < p.length; ++i) b[i] = (byte) Integer.parseInt(p[i], 16);
            return new MacAddress(b);
        }
        public byte[] toByteArray() { return bytes.clone(); }
    """,
    "android.os.Build": "public static class VERSION { public static int SDK_INT = 36; }",
    "android.os.MessageQueue": """
        public interface OnFileDescriptorEventListener {
            int EVENT_INPUT = 1;
            int onFileDescriptorEvents(java.io.FileDescriptor fd, int events);
        }
        public void addOnFileDescriptorEventListener(java.io.FileDescriptor fd, int e, OnFileDescriptorEventListener l) {}
        public void removeOnFileDescriptorEventListener(java.io.FileDescriptor fd) {}
    """,
    "android.os.Looper": """
        private static final Looper MAIN = new Looper();
        private final MessageQueue queue = new MessageQueue();
        public static Looper getMainLooper() { return MAIN; }
        public MessageQueue getQueue() { return queue; }
    """,
    "android.os.Handler": """
        public static volatile boolean defer;
        public static final java.util.concurrent.ConcurrentLinkedQueue<Runnable> queue =
                new java.util.concurrent.ConcurrentLinkedQueue<>();
        private final Looper looper;
        public Handler(Looper l) { looper = l; }
        public Looper getLooper() { return looper; }
        public boolean post(Runnable r) {
            if (defer) {
                queue.offer(r);
            } else {
                r.run();
            }
            return true;
        }
        public boolean postDelayed(Runnable r, long ms) { return true; }
        public void removeCallbacks(Runnable r) {}
        public static void drain() {
            Runnable r;
            while ((r = queue.poll()) != null) r.run();
        }
    """,
    "android.os.SystemClock": """
        public static long nowMs = 1_000L;
        public static long elapsedRealtime() { return nowMs; }
    """,
    "dev.idroid.panel.Kernel": """
        static int gen = 1;
        static boolean cpBt = true;
        static int generation() { return gen; }
        static boolean carPlayBluetooth() { return cpBt; }
    """,
    "dev.idroid.panel.BluetoothLink": """
        static android.bluetooth.BluetoothAdapter adapter = new android.bluetooth.BluetoothAdapter();
        static boolean permitted = true;
        static android.bluetooth.BluetoothAdapter adapter(android.content.Context c) { return adapter; }
        static boolean permitted(android.content.Context c) { return permitted; }
    """,
    "dev.idroid.panel.BluetoothInquiry": """
        static int deviceClass(android.bluetooth.BluetoothClass c) { return 0; }
    """,
    "dev.idroid.panel.BluetoothDiscovery": """
        static final class BondWindow { static final int VISIBLE_SECONDS = 120; }
        static final class AudioPeers<T> {}
        static final class Incoming<T> {
            private T value;
            T pending() { return value; }
            T replace(T next) { T old = value; value = next; return old; }
            void reported(T s, long t) {}
            T selected(AudioPeers<?> p, byte[] req, long now) { return value; }
        }
        static byte[] accessory(byte[] mac, int cls, int rssi, String name) { return new byte[10]; }
    """,
    "dev.idroid.panel.CarPlay": """
        static volatile Object activeRoute;
        static volatile int pendingSession;
        static volatile boolean requestApproved;
        static int targetCreations;
        static int handoffCalls;
        static int cancels;
        static Object route() { return activeRoute; }
        static int requestSession() { return pendingSession; }
        static BluetoothHandoff.Target handoffTarget() {
            ++targetCreations;
            return new BluetoothHandoff.Target() {
                boolean used;
                boolean joined;
                volatile boolean requested;
                @Override public void handoff(String s, String p, String h, int port) {
                    if (used || port < 1 || port > 65535 || CarPlayRoute.ipv4(h) == null) return;
                    used = true;
                    ++handoffCalls;
                    new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
                        pendingSession = 1;
                        joined = true;
                        requested = true;
                    });
                }
                @Override public boolean requested() { return requested; }
                @Override public void cancel() { ++cancels; }
                @Override public boolean joining() {
                    return joined && requestApproved && (pendingSession != 0 || activeRoute != null);
                }
            };
        }
    """,
    "dev.idroid.panel.BluetoothHandoff": """
        interface Target {
            void handoff(String s, String p, String h, int port);
            default boolean joining() { return false; }
            default boolean requested() { return false; }
            default void cancel() {}
        }
        private final Target target;
        BluetoothHandoff(Target t) { this.target = t; }
        void accept(byte[] data) {
            if (data.length > 0 && data[0] == 0x7f && target != null) {
                target.handoff("OEM", "pass1234", "192.0.2.1", 7000);
            }
        }
    """,
}

DRIVER = """package dev.idroid.panel;

import android.app.Activity;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothServerSocket;
import android.bluetooth.BluetoothSocket;
import android.net.LocalSocket;
import android.net.MacAddress;
import android.os.Build;
import android.os.Handler;
import android.os.SystemClock;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.PipedInputStream;
import java.io.PipedOutputStream;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

public class BluetoothCarPlaySessionTest {
    private static void check(boolean ok, String msg) {
        if (!ok) throw new AssertionError(msg);
    }

    /** Deterministic stream that signals when read() has started, blocks until released or closed,
     *  then optionally emits one payload chunk before EOF. */
    private static final class GatedInputStream extends InputStream {
        final CountDownLatch readEntered = new CountDownLatch(1);
        final CountDownLatch release = new CountDownLatch(1);
        final CountDownLatch eofReturned = new CountDownLatch(1);
        private final byte[] payload;
        private volatile boolean closed;
        private int step;

        GatedInputStream(byte[] payload) {
            this.payload = payload;
        }

        @Override public int read() throws IOException {
            byte[] b = new byte[1];
            int n = read(b, 0, 1);
            return n <= 0 ? -1 : (b[0] & 0xff);
        }

        @Override public int read(byte[] b, int off, int len) throws IOException {
            if (step == 0) {
                readEntered.countDown();
                try {
                    release.await();
                } catch (InterruptedException e) {
                    throw new IOException("interrupted");
                }
                if (closed) throw new IOException("closed");
                step = 1;
                if (payload != null && payload.length > 0) {
                    int n = Math.min(len, payload.length);
                    System.arraycopy(payload, 0, b, off, n);
                    return n;
                }
            }
            eofReturned.countDown();
            return -1;
        }

        @Override public void close() {
            closed = true;
            release.countDown();
        }
    }

    public static void main(String[] args) throws Exception {
        Build.VERSION.SDK_INT = 36;
        Handler.defer = false;
        Handler.queue.clear();
        SystemClock.nowMs = 1_000L;
        Activity act = new Activity();
        BluetoothDevice car = new BluetoothDevice("AA:BB:CC:DD:EE:01");
        BluetoothDevice stranger = new BluetoothDevice("AA:BB:CC:DD:EE:02");

        // 1. Session opens bounded peer-only reconnect listener without any second inquiry.
        PipedOutputStream out1 = new PipedOutputStream();
        BluetoothSocket sock1 = new BluetoothSocket(car);
        sock1.in = new PipedInputStream(out1);
        CarPlay.targetCreations = 0;
        CarPlay.handoffCalls = 0;
        CarPlay.activeRoute = null;
        CarPlay.pendingSession = 0;
        CarPlay.requestApproved = false;
        BluetoothCarPlay.Session session = new BluetoothCarPlay.Session(act, sock1, 16);
        check(CarPlay.targetCreations == 1 && !session.joining(), "one handoffTarget per selected session");
        session.attachOwner();
        for (int i = 0; i < 200 && BluetoothLink.adapter.lastServer == null; ++i) Thread.sleep(5);
        check(BluetoothLink.adapter.lastServer != null, "reconnect listener starts after attachOwner");

        // Open first RFCOMM port and consume the one-shot Wi-Fi handoff target (pendingSession=1).
        int[] disconnects = {0};
        BluetoothRfcomm.GuestPort gp1 = new BluetoothRfcomm.GuestPort() {
            @Override public void send(byte[] d) {}
            @Override public void disconnected() { ++disconnects[0]; }
        };
        BluetoothRfcomm.Accessory acc1 = session.open(gp1);
        out1.write(new byte[]{0x7f});
        out1.flush();
        for (int i = 0; i < 200 && CarPlay.handoffCalls == 0; ++i) { session.pump(); Thread.sleep(5); }
        check(CarPlay.handoffCalls == 1 && CarPlay.pendingSession == 1 && !session.joining(),
                "first socket consumes one-shot handoff target; joining() stays false before guest approval");
        CarPlay.requestApproved = true;
        check(session.joining(), "Session.joining() forwards target.joining() once request is approved");

        // 2. Peer EOF while Wi-Fi request is active enters reconnect wait; guest open() throws IOException.
        out1.close();
        for (int i = 0; i < 200 && disconnects[0] == 0; ++i) { session.pump(); Thread.sleep(5); }
        check(disconnects[0] == 1 && !session.hasAttachedSocket() && session.keySize() >= 0,
                "EOF during active Wi-Fi request enters reconnect window while keeping ACL alive");
        boolean threwIo = false;
        try {
            session.open(gp1);
        } catch (IOException expected) {
            threwIo = true;
        }
        check(threwIo, "open() during reconnect wait throws IOException instead of NPE");

        // 3. Reconnect listener rejects unrelated peer, and tryReattach rejects invalid encryption metadata.
        BluetoothSocket strangerSock = new BluetoothSocket(stranger);
        BluetoothLink.adapter.lastServer.queue.offer(strangerSock);
        for (int i = 0; i < 200 && !strangerSock.closed; ++i) Thread.sleep(5);
        check(strangerSock.closed && !session.hasAttachedSocket(), "stranger socket must be rejected");
        BluetoothSocket badMeta = new BluetoothSocket(car);
        check(!session.tryReattach(badMeta, 3), "invalid nonzero keySize must be rejected");
        check(!session.tryReattach(badMeta, 20), "oversized keySize must be rejected");

        // 4. Valid replacement arrives via the reconnect listener (no second inquiry) with unknown keySize=0 on API 36.
        BluetoothSocket sock2 = new BluetoothSocket(car);
        sock2.in = new ByteArrayInputStream(new byte[]{0x7f});
        BluetoothLink.adapter.lastServer.queue.offer(sock2);
        for (int i = 0; i < 200 && !session.hasAttachedSocket(); ++i) Thread.sleep(5);
        check(session.hasAttachedSocket(), "replacement socket attached via reconnect listener");
        check(session.keySize() == 0, "replacement keySize=0 must not inherit old socket's 16");

        // Before consumeReattachNeeded(), an old guest channel calling open() must be rejected.
        threwIo = false;
        try {
            session.open(gp1);
        } catch (IOException expected) {
            threwIo = true;
        }
        check(threwIo, "pending replacement must not be claimed before consumeReattachNeeded()");
        check(session.consumeReattachNeeded(), "consumeReattachNeeded reports pending replacement once");
        check(!session.consumeReattachNeeded(), "consumeReattachNeeded clears after consumption");

        // Replacement opens cleanly, reuses the SAME one-shot handoff target (no second Wi-Fi request).
        int[] disconnects2 = {0};
        BluetoothRfcomm.Accessory acc2 = session.open(new BluetoothRfcomm.GuestPort() {
            @Override public void send(byte[] d) {}
            @Override public void disconnected() { ++disconnects2[0]; }
        });
        for (int i = 0; i < 200 && disconnects2[0] == 0; ++i) { session.pump(); Thread.sleep(5); }
        check(CarPlay.targetCreations == 1 && CarPlay.handoffCalls == 1,
                "replacement socket must not reset one-shot handoff permission");
        acc1.close();
        acc2.close();

        // 5. While Wi-Fi route/request is active, ACL stays alive beyond 90 s (including while focus
        // is temporarily lost to Android's Wi-Fi prompt); once Wi-Fi ends after handoff was already
        // spent (even without focus loss, e.g. pre-approved network) and RFCOMM is closed,
        // keySize() retires immediately (-1) and joining() is false.
        act.focused = false;
        check(session.joining(), "joining() stays true while focus is away during active request");
        act.focused = true;
        SystemClock.nowMs += 120_000L;
        check(session.keySize() >= 0, "active Wi-Fi request keeps reconnect window alive");
        CarPlay.pendingSession = 0;
        CarPlay.activeRoute = null;
        check(!session.joining() && session.keySize() == -1,
                "spent handoff with no active Wi-Fi retires session on EOF even while focused");
        check(CarPlay.cancels == 0, "losing RFCOMM must not cancel the session's handoff target");
        session.close();
        check(!session.joining() && BluetoothLink.adapter.lastServer.closed && act.lastReceiver == null,
                "close() tears down reconnect server and receiver");
        session.close();
        check(CarPlay.cancels == 1, "close() cancels the handoff target once");

        // 6. Before any handoff is sent (e.g. auth-only RFCOMM), reconnect window lasts 90 s then expires.
        SystemClock.nowMs = 150_000L;
        BluetoothSocket authSock = new BluetoothSocket(car);
        authSock.in = new ByteArrayInputStream(new byte[]{0x01});
        BluetoothCarPlay.Session authSession = new BluetoothCarPlay.Session(act, authSock, 16);
        int[] authDisc = {0};
        authSession.open(new BluetoothRfcomm.GuestPort() {
            @Override public void send(byte[] d) {}
            @Override public void disconnected() { ++authDisc[0]; }
        });
        for (int i = 0; i < 200 && authDisc[0] == 0; ++i) { authSession.pump(); Thread.sleep(5); }
        check(authDisc[0] == 1 && authSession.keySize() == 16,
                "pre-handoff EOF enters 90 s reconnect window");
        SystemClock.nowMs += 89_999L;
        check(authSession.keySize() == 16, "pre-handoff reconnect window alive before 90 s");
        SystemClock.nowMs += 1L;
        check(authSession.keySize() == -1, "pre-handoff reconnect window expires at 90 s");
        authSession.close();

        // 7. Deterministic delayed-read test: replacement arrives BEFORE the retiring reader thread
        // delivers the final CarPlayStartSession bytes + EOF. The first pump() with an empty queue
        // must NOT discard the retiring reader; final bytes and handoff must arrive first, then
        // ownership switches on EOF.
        SystemClock.nowMs = 300_000L;
        CarPlay.targetCreations = 0;
        CarPlay.handoffCalls = 0;
        CarPlay.pendingSession = 0;
        CarPlay.activeRoute = null;
        GatedInputStream delayedIn = new GatedInputStream(new byte[]{0x7f, 0x01, 0x02});
        BluetoothSocket delayedSock1 = new BluetoothSocket(car);
        delayedSock1.in = delayedIn;
        BluetoothCarPlay.Session delayedSession = new BluetoothCarPlay.Session(act, delayedSock1, 16);
        delayedSession.attachOwner();
        int[] delayedBytes = {0};
        int[] delayedDisc = {0};
        BluetoothRfcomm.Accessory delayedAcc1 = delayedSession.open(new BluetoothRfcomm.GuestPort() {
            @Override public void send(byte[] d) { delayedBytes[0] += d.length; }
            @Override public void disconnected() { ++delayedDisc[0]; }
        });
        check(delayedIn.readEntered.await(2, TimeUnit.SECONDS), "retiring reader entered read()");
        BluetoothSocket delayedSock2 = new BluetoothSocket(car);
        delayedSock2.in = new ByteArrayInputStream(new byte[]{0x11});
        check(delayedSession.tryReattach(delayedSock2, 16), "replacement stages while reader is blocked");
        // First pump while queue is momentarily empty and EOF has not arrived: must keep retiring reader!
        delayedSession.pump();
        check(!delayedSession.consumeReattachNeeded(), "first empty pump must not promote before EOF");
        check(!delayedSock1.closed && delayedBytes[0] == 0 && CarPlay.handoffCalls == 0,
                "retiring socket stays live until it drains its final bytes");
        // Now release final CarPlayStartSession bytes + EOF from the old socket.
        delayedIn.release.countDown();
        check(delayedIn.eofReturned.await(2, TimeUnit.SECONDS), "retiring reader reached EOF");
        for (int i = 0; i < 200 && delayedDisc[0] == 0; ++i) { delayedSession.pump(); Thread.sleep(2); }
        check(delayedBytes[0] == 3 && delayedDisc[0] == 1 && CarPlay.handoffCalls == 1,
                "delayed final handoff bytes must reach original GuestPort and BluetoothHandoff");
        check(delayedSession.consumeReattachNeeded(), "replacement promotes once retiring reader reaches EOF");
        check(delayedSock1.closed && !delayedSock2.closed, "old socket closed and replacement preserved");
        delayedAcc1.close();
        delayedSession.close();

        // 7b. Failed guest write while a replacement is staged must NOT abandon the retiring
        // reader's final CarPlayStartSession bytes: keep draining into BluetoothHandoff until EOF
        // without forwarding to the already-closed GuestPort, then promote the replacement.
        SystemClock.nowMs = 350_000L;
        CarPlay.targetCreations = 0;
        CarPlay.handoffCalls = 0;
        CarPlay.pendingSession = 0;
        CarPlay.activeRoute = null;
        GatedInputStream writeFailIn = new GatedInputStream(new byte[]{0x7f, 0x09});
        BluetoothSocket writeFailSock1 = new BluetoothSocket(car);
        writeFailSock1.in = writeFailIn;
        writeFailSock1.out = new java.io.OutputStream() {
            @Override public void write(int b) throws IOException {
                throw new IOException("broken pipe");
            }
        };
        BluetoothCarPlay.Session writeFailSession = new BluetoothCarPlay.Session(act, writeFailSock1, 16);
        writeFailSession.attachOwner();
        boolean[] wfGuestClosed = {false};
        int[] wfGuestBytes = {0};
        int[] wfGuestDisc = {0};
        BluetoothRfcomm.Accessory wfAcc1 = writeFailSession.open(new BluetoothRfcomm.GuestPort() {
            @Override public void send(byte[] d) throws IOException {
                if (wfGuestClosed[0]) throw new IOException("RFCOMM port closed");
                wfGuestBytes[0] += d.length;
            }
            @Override public void disconnected() throws IOException {
                if (wfGuestClosed[0]) throw new AssertionError("duplicate disconnected after close");
                ++wfGuestDisc[0];
            }
        });
        check(writeFailIn.readEntered.await(2, TimeUnit.SECONDS), "write-fail retiring reader entered read()");
        BluetoothSocket writeFailSock2 = new BluetoothSocket(car);
        writeFailSock2.in = new ByteArrayInputStream(new byte[]{0x55});
        check(writeFailSession.tryReattach(writeFailSock2, 16), "replacement staged before guest write fails");
        // Head unit dropped old socket; guest write throws and BluetoothRfcomm closes the accessory.
        writeFailSock1.connected = false;
        boolean wfThrew = false;
        try {
            wfAcc1.send(new byte[]{0x01, 0x02});
        } catch (IOException expected) {
            wfThrew = true;
            wfGuestClosed[0] = true;
            wfAcc1.close();
        }
        check(wfThrew, "guest write to dead old socket must throw IOException");
        check(!writeFailSock1.closed && !writeFailSession.consumeReattachNeeded(),
                "failed guest write with staged replacement must keep retiring reader draining");
        check(writeFailSession.keySize() >= 0,
                "staged bonded replacement keeps ACL alive while dead old socket drains");
        writeFailSession.pump();
        check(!writeFailSock1.closed && !writeFailSession.consumeReattachNeeded() && CarPlay.handoffCalls == 0,
                "empty pump after failed write must still wait for retiring reader EOF");
        // Now deliver the delayed final handoff bytes and EOF.
        writeFailIn.release.countDown();
        check(writeFailIn.eofReturned.await(2, TimeUnit.SECONDS), "write-fail retiring reader reached EOF");
        boolean promoted = false;
        for (int i = 0; i < 200 && !promoted; ++i) {
            writeFailSession.pump();
            promoted = writeFailSession.consumeReattachNeeded();
            if (!promoted) Thread.sleep(2);
        }
        check(promoted, "replacement promotes once retiring reader finishes draining after failed write");
        check(CarPlay.handoffCalls == 1 && CarPlay.pendingSession == 1,
                "final CarPlayStartSession bytes must reach BluetoothHandoff despite prior write failure");
        check(wfGuestBytes[0] == 0 && wfGuestDisc[0] == 0,
                "closed GuestPort must not receive post-close sends or duplicate disconnect");
        check(writeFailSock1.closed && !writeFailSock2.closed,
                "old socket closed at EOF and replacement preserved");
        byte[] wfGotFrom2 = {0};
        int[] wfDisc2 = {0};
        writeFailSession.open(new BluetoothRfcomm.GuestPort() {
            @Override public void send(byte[] d) { if (d.length > 0) wfGotFrom2[0] = d[0]; }
            @Override public void disconnected() { ++wfDisc2[0]; }
        });
        for (int i = 0; i < 200 && wfDisc2[0] == 0; ++i) { writeFailSession.pump(); Thread.sleep(2); }
        check(wfGotFrom2[0] == 0x55, "promoted replacement socket delivers data cleanly");
        writeFailSession.close();

        // 8. Bounded retirement for a retiring socket that stays open and never sends EOF.
        SystemClock.nowMs = 400_000L;
        CarPlay.pendingSession = 0;
        CarPlay.activeRoute = null;
        GatedInputStream stalledIn = new GatedInputStream(null);
        BluetoothSocket stalledSock1 = new BluetoothSocket(car);
        stalledSock1.in = stalledIn;
        BluetoothCarPlay.Session stalledSession = new BluetoothCarPlay.Session(act, stalledSock1, 16);
        stalledSession.open(new BluetoothRfcomm.GuestPort() {
            @Override public void send(byte[] d) {}
            @Override public void disconnected() {}
        });
        check(stalledIn.readEntered.await(2, TimeUnit.SECONDS), "stalled reader entered read()");
        BluetoothSocket stalledSock2 = new BluetoothSocket(car);
        stalledSock2.in = new ByteArrayInputStream(new byte[]{0x22});
        check(stalledSession.tryReattach(stalledSock2, 16), "replacement staged against stalled socket");
        SystemClock.nowMs += 1_499L;
        stalledSession.pump();
        check(!stalledSession.consumeReattachNeeded() && !stalledSock1.closed,
                "stalled socket stays open until retirement deadline");
        SystemClock.nowMs += 1L;
        stalledSession.pump();
        check(stalledSession.consumeReattachNeeded() && stalledSock1.closed && !stalledSock2.closed,
                "stalled socket is force-retired at deadline and replacement promoted");
        stalledSession.close();

        // 9. Two successive replacements during EOF delivery: socket C arriving inside the
        // retiring reader's disconnected() callback (after reader is cleared, before pump()
        // promotes B) must supersede B instead of letting B close C.
        SystemClock.nowMs = 500_000L;
        CarPlay.pendingSession = 0;
        CarPlay.activeRoute = null;
        GatedInputStream eofIn = new GatedInputStream(new byte[]{0x05});
        BluetoothSocket sockA = new BluetoothSocket(car);
        sockA.in = eofIn;
        BluetoothSocket sockB = new BluetoothSocket(car);
        sockB.in = new ByteArrayInputStream(new byte[]{0x33});
        BluetoothSocket sockC = new BluetoothSocket(car);
        sockC.in = new ByteArrayInputStream(new byte[]{0x42});
        BluetoothCarPlay.Session dualSession = new BluetoothCarPlay.Session(act, sockA, 16);
        boolean[] cAccepted = {false};
        int[] aDisc = {0};
        dualSession.open(new BluetoothRfcomm.GuestPort() {
            @Override public void send(byte[] d) {}
            @Override public void disconnected() {
                ++aDisc[0];
                // At this exact point reader and socket are null, while sockB is still pendingSocket.
                cAccepted[0] = dualSession.tryReattach(sockC, 16);
            }
        });
        check(eofIn.readEntered.await(2, TimeUnit.SECONDS), "sockA reader entered read()");
        check(dualSession.tryReattach(sockB, 16), "sockB staged while sockA active");
        eofIn.release.countDown();
        check(eofIn.eofReturned.await(2, TimeUnit.SECONDS), "sockA reached EOF");
        for (int i = 0; i < 200 && aDisc[0] == 0; ++i) { dualSession.pump(); Thread.sleep(2); }
        check(aDisc[0] == 1 && cAccepted[0], "sockC accepted during EOF disconnected() callback");
        check(sockA.closed && sockB.closed && !sockC.closed,
                "newer sockC must supersede older staged sockB and close sockB");
        check(dualSession.consumeReattachNeeded(), "pump() promotes sockC for restart");
        byte[] gotFromC = {0};
        int[] cDisc = {0};
        dualSession.open(new BluetoothRfcomm.GuestPort() {
            @Override public void send(byte[] d) { if (d.length > 0) gotFromC[0] = d[0]; }
            @Override public void disconnected() { ++cDisc[0]; }
        });
        for (int i = 0; i < 200 && cDisc[0] == 0; ++i) { dualSession.pump(); Thread.sleep(2); }
        check(gotFromC[0] == 0x42, "opened replacement must be sockC, not superseded sockB");
        dualSession.close();

        // 10. Fresh inquiry vs. spent Wi-Fi handoff (with queued main-thread Handler posts).
        SystemClock.nowMs = 600_000L;
        CarPlay.targetCreations = 0;
        CarPlay.handoffCalls = 0;
        CarPlay.pendingSession = 0;
        CarPlay.activeRoute = null;
        Handler.defer = true;
        Handler.queue.clear();
        PipedOutputStream spentOut = new PipedOutputStream();
        BluetoothSocket spentSock = new BluetoothSocket(car);
        spentSock.in = new PipedInputStream(spentOut);
        BluetoothCarPlay.Session spentSession = new BluetoothCarPlay.Session(act, spentSock, 16);
        spentSession.attachOwner();
        Handler.drain();
        int[] spentDisc = {0};
        spentSession.open(new BluetoothRfcomm.GuestPort() {
            @Override public void send(byte[] d) {}
            @Override public void disconnected() { ++spentDisc[0]; }
        });
        spentOut.write(new byte[]{0x7f});
        spentOut.flush();
        for (int i = 0; i < 200 && CarPlay.handoffCalls == 0; ++i) { spentSession.pump(); Thread.sleep(2); }
        // Before main-thread join() post runs, session must NOT look spent yet!
        check(CarPlay.handoffCalls == 1 && CarPlay.pendingSession == 0 && !spentSession.isHandoffSpent(),
                "session must not be treated as spent before queued join() runs on main thread");
        Handler.drain();
        check(CarPlay.pendingSession == 1 && !spentSession.isHandoffSpent(),
                "active Wi-Fi request keeps session non-spent");

        // While Wi-Fi request is active, a foreground inquiry receiving the same peer hot-reattaches
        // to the live session without replacing its one-shot handoff target.
        BluetoothLink.adapter.lastServer = null;
        BluetoothCarPlay activeInquiry = new BluetoothCarPlay(act, new LocalSocket());
        activeInquiry.listen();
        Handler.drain();
        for (int i = 0; i < 200 && BluetoothLink.adapter.lastServer == null; ++i) Thread.sleep(2);
        BluetoothServerSocket activeInqSrv = BluetoothLink.adapter.lastServer;
        BluetoothSocket hotSock = new BluetoothSocket(car);
        hotSock.in = new ByteArrayInputStream(new byte[]{0x01});
        activeInqSrv.queue.offer(hotSock);
        for (int i = 0; i < 200 && Handler.queue.isEmpty(); ++i) Thread.sleep(2);
        Handler.drain();
        check(activeInquiry.candidate() == null && !hotSock.closed,
                "active non-spent session still accepts hot reattach from inquiry");
        activeInquiry.close();
        Handler.drain();

        // Now decline/lose Wi-Fi and close RFCOMM: session becomes spent and retires.
        spentOut.close();
        for (int i = 0; i < 200 && spentDisc[0] == 0; ++i) { spentSession.pump(); Thread.sleep(2); }
        // Drain hotSock too so no active RFCOMM remains, then lose Wi-Fi.
        check(spentSession.consumeReattachNeeded(), "hotSock promoted after spentSock EOF");
        int[] hotDisc = {0};
        spentSession.open(new BluetoothRfcomm.GuestPort() {
            @Override public void send(byte[] d) {}
            @Override public void disconnected() { ++hotDisc[0]; }
        });
        for (int i = 0; i < 200 && hotDisc[0] == 0; ++i) { spentSession.pump(); Thread.sleep(2); }
        CarPlay.pendingSession = 0;
        CarPlay.activeRoute = null;
        check(spentSession.isHandoffSpent() && spentSession.keySize() == -1,
                "declined/lost Wi-Fi with closed RFCOMM marks session spent and retires it");

        // Even if a spent session still had an open RFCOMM socket (e.g. before EOF), a fresh
        // inquiry for the same peer must NOT route into it: it must retire the spent session
        // and present a selectable candidate with a fresh one-shot handoff target.
        BluetoothSocket lingeringSock = new BluetoothSocket(car);
        lingeringSock.in = new GatedInputStream(null);
        BluetoothCarPlay.Session lingeringSpent = new BluetoothCarPlay.Session(act, lingeringSock, 16);
        lingeringSpent.attachOwner();
        Handler.drain();
        PipedOutputStream lingOut = new PipedOutputStream();
        lingeringSock.in = new PipedInputStream(lingOut);
        lingeringSpent.open(new BluetoothRfcomm.GuestPort() {
            @Override public void send(byte[] d) {}
            @Override public void disconnected() {}
        });
        lingOut.write(new byte[]{0x7f});
        lingOut.flush();
        for (int i = 0; i < 200 && CarPlay.handoffCalls < 2; ++i) { lingeringSpent.pump(); Thread.sleep(2); }
        Handler.drain();
        // Wi-Fi request declined while RFCOMM still open.
        CarPlay.pendingSession = 0;
        CarPlay.activeRoute = null;
        check(lingeringSpent.isHandoffSpent(), "session is spent once Wi-Fi request is declined");

        BluetoothLink.adapter.lastServer = null;
        BluetoothCarPlay freshInquiry = new BluetoothCarPlay(act, new LocalSocket());
        freshInquiry.listen();
        Handler.drain();
        // Starting the fresh foreground inquiry must retire the settled, spent session
        // immediately, even while its old RFCOMM socket is still open and before any
        // replacement socket is offered.
        check(lingeringSpent.keySize() == -1 && lingeringSock.closed && !lingeringSpent.hasAttachedSocket(),
                "fresh inquiry must retire spent session with open RFCOMM socket before any socket is offered");
        for (int i = 0; i < 200 && BluetoothLink.adapter.lastServer == null; ++i) Thread.sleep(2);
        BluetoothServerSocket freshSrv = BluetoothLink.adapter.lastServer;
        BluetoothSocket freshSock = new BluetoothSocket(car);
        freshSock.in = new ByteArrayInputStream(new byte[]{0x7f});
        freshSrv.queue.offer(freshSock);
        for (int i = 0; i < 200 && Handler.queue.isEmpty(); ++i) Thread.sleep(2);
        Handler.drain();
        BluetoothCarPlay.Candidate cand = freshInquiry.candidate();
        check(cand != null && cand.socket == freshSock && !freshSock.closed,
                "fresh inquiry after spent handoff must report selectable candidate instead of reattaching");
        byte[] req = new byte[7];
        System.arraycopy(MacAddress.fromString(car.getAddress()).toByteArray(), 0, req, 1, 6);
        int targetsBefore = CarPlay.targetCreations;
        BluetoothCarPlay.Session freshSession = freshInquiry.take(new BluetoothDiscovery.AudioPeers<>(), req, SystemClock.nowMs);
        check(freshSession != null && CarPlay.targetCreations == targetsBefore + 1,
                "fresh selection creates a new Session with a fresh one-shot handoff target");
        int[] freshDisc = {0};
        freshSession.open(new BluetoothRfcomm.GuestPort() {
            @Override public void send(byte[] d) {}
            @Override public void disconnected() { ++freshDisc[0]; }
        });
        for (int i = 0; i < 200 && freshDisc[0] == 0; ++i) { freshSession.pump(); Thread.sleep(2); }
        Handler.drain();
        check(CarPlay.handoffCalls == 3 && CarPlay.pendingSession == 1,
                "freshly selected session can request Wi-Fi again");
        freshSession.close();
        spentSession.close();
        lingOut.close();
        Handler.drain();
        Handler.defer = false;

        // 11. Rapid pause -> resume -> close with delayed old listener thread cleanup: the retiring
        // thread's finally block must never clear the successor listener's server reference.
        SystemClock.nowMs = 700_000L;
        CarPlay.pendingSession = 0;
        CarPlay.activeRoute = null;
        BluetoothSocket raceSock = new BluetoothSocket(car);
        BluetoothCarPlay.Session raceSession = new BluetoothCarPlay.Session(act, raceSock, 16);
        BluetoothLink.adapter.lastServer = null;
        raceSession.attachOwner();
        for (int i = 0; i < 200 && BluetoothLink.adapter.lastServer == null; ++i) Thread.sleep(5);
        BluetoothServerSocket firstSrv = BluetoothLink.adapter.lastServer;
        check(firstSrv != null, "first reconnect listener started");
        CountDownLatch gate = new CountDownLatch(1);
        CountDownLatch firstExited = new CountDownLatch(1);
        firstSrv.delayCloseGate = gate;
        firstSrv.acceptExited = firstExited;
        check(firstSrv.acceptEntered.await(2, TimeUnit.SECONDS), "first listener entered accept()");
        raceSession.pauseReconnectListener();
        check(firstSrv.closed, "pause closes first server");
        // Resume immediately while first listener thread is still blocked in its unwind path.
        raceSession.ensureReconnectListener();
        for (int i = 0; i < 200 && BluetoothLink.adapter.lastServer == firstSrv; ++i) Thread.sleep(5);
        BluetoothServerSocket secondSrv = BluetoothLink.adapter.lastServer;
        check(secondSrv != null && secondSrv != firstSrv && !secondSrv.closed,
                "successor reconnect listener started cleanly");
        check(secondSrv.acceptEntered.await(2, TimeUnit.SECONDS), "successor listener entered accept()");
        // Release the retiring first thread so its finally runs AFTER secondSrv is published.
        gate.countDown();
        check(firstExited.await(2, TimeUnit.SECONDS), "first listener thread unwound");
        // Now close the session: secondSrv must still be tracked and closed cleanly!
        raceSession.close();
        check(secondSrv.closed, "close() must still close successor listener after old thread unwinds");

        // 12. When both the retiring socket and a staged replacement are connected and bonded on
        // API 36, keySize() must report the staged replacement's observed key size (matching
        // active), not the retiring socket's stale size; unbonded pending falls back to socket.
        SystemClock.nowMs = 800_000L;
        Build.VERSION.SDK_INT = 36;
        GatedInputStream dualKeyIn = new GatedInputStream(null);
        BluetoothSocket liveOld = new BluetoothSocket(car);
        liveOld.in = dualKeyIn;
        BluetoothCarPlay.Session dualKeySession = new BluetoothCarPlay.Session(act, liveOld, 16);
        dualKeySession.open(new BluetoothRfcomm.GuestPort() {
            @Override public void send(byte[] d) {}
            @Override public void disconnected() {}
        });
        check(dualKeyIn.readEntered.await(2, TimeUnit.SECONDS), "liveOld reader entered read()");
        BluetoothSocket pendingZero = new BluetoothSocket(car);
        pendingZero.in = new ByteArrayInputStream(new byte[]{0x01});
        check(dualKeySession.tryReattach(pendingZero, 0), "staged replacement with unknown keySize=0");
        check(dualKeySession.keySize() == 0,
                "keySize() must report pendingSocket keySize=0 while retiring socket is still bonded");
        BluetoothSocket pendingEight = new BluetoothSocket(car);
        pendingEight.in = new ByteArrayInputStream(new byte[]{0x02});
        check(dualKeySession.tryReattach(pendingEight, 8), "newer replacement supersedes with keySize=8");
        check(dualKeySession.keySize() == 8,
                "keySize() must report newer pendingSocket keySize=8 while retiring socket is still bonded");
        pendingEight.connected = false;
        check(dualKeySession.keySize() == 16,
                "keySize() falls back to retiring socket's observedSize when pendingSocket is no longer bonded");
        dualKeySession.close();

        // Reverse case: retiring socket had unknown keySize=0 and staged replacement reports 16.
        GatedInputStream zeroOldIn = new GatedInputStream(null);
        BluetoothSocket liveZero = new BluetoothSocket(car);
        liveZero.in = zeroOldIn;
        BluetoothCarPlay.Session reverseKeySession = new BluetoothCarPlay.Session(act, liveZero, 0);
        reverseKeySession.open(new BluetoothRfcomm.GuestPort() {
            @Override public void send(byte[] d) {}
            @Override public void disconnected() {}
        });
        check(zeroOldIn.readEntered.await(2, TimeUnit.SECONDS), "liveZero reader entered read()");
        BluetoothSocket pendingSixteen = new BluetoothSocket(car);
        pendingSixteen.in = new ByteArrayInputStream(new byte[]{0x03});
        check(reverseKeySession.tryReattach(pendingSixteen, 16), "staged replacement with keySize=16");
        check(reverseKeySession.keySize() == 16,
                "keySize() must report pendingSocket keySize=16 when retiring socket had unknown keySize=0");
        // On API 37+, live EncryptionStatus remains authoritative over observed broadcast sizes.
        Build.VERSION.SDK_INT = 37;
        car.encStatus.keySize = 12;
        check(reverseKeySession.keySize() == 12, "API 37+ EncryptionStatus overrides observed sizes");
        Build.VERSION.SDK_INT = 36;
        car.encStatus.keySize = 16;
        reverseKeySession.close();

        System.out.println("BluetoothCarPlaySessionTest: ok");
    }
}
"""


class BluetoothCarPlayTest(unittest.TestCase):
    def test_reconnect_session_lifecycle(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            abstracts = {"BroadcastReceiver"}
            interfaces = {"Target"}
            base = {
                "Activity": " extends android.content.Context",
                "BluetoothSocket": " implements java.io.Closeable",
                "BluetoothServerSocket": " implements java.io.Closeable",
                "LocalSocket": " implements java.io.Closeable",
            }
            for qualified, body in STUBS.items():
                package, name = qualified.rsplit(".", 1)
                if name in abstracts:
                    kind = "abstract class"
                elif name in interfaces:
                    kind = "interface"
                else:
                    kind = "class"
                (folder / (name + ".java")).write_text(
                    f"package {package}; public {kind} {name}{base.get(name, '')} {{{body}}}\n")
            (folder / "BluetoothCarPlaySessionTest.java").write_text(DRIVER)
            sources = [
                PANEL / "BluetoothCarPlay.java",
                PANEL / "BluetoothRfcomm.java",
                PANEL / "CarPlayRoute.java",
            ]
            subprocess.run(["javac", "--release", "8", "-Xlint:-options", "-d", tmp,
                            *folder.glob("*.java"), *sources], check=True)
            subprocess.run(["java", "-cp", tmp, "dev.idroid.panel.BluetoothCarPlaySessionTest"], check=True, timeout=15)
