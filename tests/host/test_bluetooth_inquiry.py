# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the actual Classic inquiry on a simulated 24B156 clock, without a radio."""

from pathlib import Path
import subprocess
import tempfile
import unittest


PANEL = Path(__file__).resolve().parents[2] / "app/src/dev/idroid/panel"

STUBS = {
    "android.Manifest": 'public static class permission { public static final String BLUETOOTH_PRIVILEGED = ""; }',
    "android.os.Build": "public static class VERSION { public static int SDK_INT = 37; }",
    "android.os.SystemClock": "public static long now; public static long elapsedRealtime() { return now; }",
    "android.content.Context": """
        public static final int RECEIVER_EXPORTED = 1;
        public static BroadcastReceiver listener;
        public <T> T getSystemService(Class<T> type) { return type.cast(new android.bluetooth.BluetoothManager()); }
        public void registerReceiver(BroadcastReceiver r, IntentFilter f, String p, Object h, int flags) { listener=r; }
        public void unregisterReceiver(BroadcastReceiver r) { listener=null; }
    """,
    "android.content.BroadcastReceiver": "public void onReceive(Context c, Intent i) {}",
    "android.content.Intent": """
        public String getAction() { return android.bluetooth.BluetoothDevice.ACTION_ACL_CONNECTED; }
        public <T> T getParcelableExtra(String name) { return null; }
        public String getStringExtra(String name) { return null; }
        public int getIntExtra(String name, int fallback) { return fallback; }
        public short getShortExtra(String name, short fallback) { return fallback; }
    """,
    "android.content.IntentFilter": "public IntentFilter(String action) {} public void addAction(String action) {}",
    "android.bluetooth.BluetoothManager": """
        public java.util.List<BluetoothDevice> getConnectedDevices(int p) { return java.util.Collections.emptyList(); }
    """,
    "android.bluetooth.BluetoothProfile": """
        public static final int A2DP=2, HEADSET=1, GATT=7, GATT_SERVER=8, STATE_CONNECTED=2, STATE_DISCONNECTED=0;
    """,
    "android.bluetooth.BluetoothAdapter": """
        public static final String ACTION_CONNECTION_STATE_CHANGED="changed", ACTION_DISCOVERY_FINISHED="finished",
            ACTION_STATE_CHANGED="state";
        public static int connected;
        public static long started, cancelled;
        public boolean isEnabled() { return true; }
        public int getProfileConnectionState(int profile) { return profile == connected ? 2 : 0; }
        public java.util.Set<BluetoothDevice> getBondedDevices() { return java.util.Collections.emptySet(); }
        public boolean isDiscovering() { return false; }
        public boolean startDiscovery() { started = android.os.SystemClock.now; return true; }
        public void cancelDiscovery() { cancelled = android.os.SystemClock.now; }
    """,
    "android.bluetooth.BluetoothDevice": """
        public static final int TRANSPORT_BREDR=1, TRANSPORT_LE=2, DEVICE_TYPE_UNKNOWN=0, DEVICE_TYPE_CLASSIC=1,
            DEVICE_TYPE_DUAL=3;
        public static final String ACTION_FOUND="found", ACTION_NAME_CHANGED="name", ACTION_CLASS_CHANGED="class",
            ACTION_ACL_CONNECTED="acl", EXTRA_DEVICE="", EXTRA_DISCOVERY_RESULT_TYPE="", EXTRA_RSSI="", EXTRA_NAME="",
            EXTRA_CLASS="";
        public boolean isConnected(int transport) { return false; }
        public BluetoothClass getBluetoothClass() { return new BluetoothClass(); }
        public String getName() { return "test"; }
        public String getAddress() { return ""; }
        public int getType() { return DEVICE_TYPE_CLASSIC; }
    """,
    "android.bluetooth.BluetoothClass": """
        public static class Device { public static class Major { public static final int AUDIO_VIDEO=1024; } }
        public int getMajorDeviceClass() { return Device.Major.AUDIO_VIDEO; }
        public int getDeviceClass() { return Device.Major.AUDIO_VIDEO; }
        public boolean hasService(int bit) { return false; }
    """,
    "android.net.MacAddress": """
        public static MacAddress fromString(String value) { return new MacAddress(); }
        public byte[] toByteArray() { return new byte[6]; }
    """,
    "android.system.ErrnoException": "",
    "android.system.StructPollfd": "public java.io.FileDescriptor fd = new java.io.FileDescriptor();",
    "android.system.OsConstants": "public static final int SHUT_RDWR=2;",
    "android.system.Os": """
        public static boolean shortWrite, acl, ended;
        public static long written;
        public static int poll(StructPollfd[] fds, int timeout) throws ErrnoException {
            android.os.SystemClock.now += timeout;
            if (acl && android.os.SystemClock.now >= 2000) {
                acl = false;
                android.content.Context.listener.onReceive(null, new android.content.Intent());
            }
            return ended || android.os.SystemClock.now >= 5120 ? 1 : 0;
        }
        public static void shutdown(java.io.FileDescriptor fd, int how) throws ErrnoException { ended=true; }
        public static int write(java.io.FileDescriptor fd, byte[] b, int offset, int size)
                throws java.io.IOException, ErrnoException {
            written = android.os.SystemClock.now;
            return shortWrite ? size-1 : size;
        }
    """,
    "dev.idroid.panel.Kernel": "static boolean carPlayBluetooth() { return true; }",
    "dev.idroid.panel.BluetoothLink": """
        static android.bluetooth.BluetoothAdapter adapter(android.content.Context c) {
            return new android.bluetooth.BluetoothAdapter();
        }
    """,
    "dev.idroid.panel.BluetoothOutput": """
        static android.bluetooth.BluetoothDevice active(android.content.Context c, android.bluetooth.BluetoothAdapter a) {
            return new android.bluetooth.BluetoothDevice();
        }
    """,
    "dev.idroid.panel.BluetoothCarPlay": """
        static class Candidate {
            byte[] record = new byte[14];
            boolean sent;
            void reported() { sent=true; }
        }
    """,
    "dev.idroid.panel.BluetoothPairing": """
        BluetoothDiscovery.AudioPeers<android.bluetooth.BluetoothDevice> audio = new BluetoothDiscovery.AudioPeers<>();
        BluetoothCarPlay.Candidate candidate;
        BluetoothCarPlay.Candidate carCandidate() { return android.os.SystemClock.now >= 3100 ? candidate : null; }
    """,
}

DRIVER = """package dev.idroid.panel;
import android.bluetooth.*;
import android.content.Context;
import android.os.SystemClock;
import android.system.*;

public class InquiryReplay {
    private static void check(boolean ok) { if (!ok) throw new AssertionError(); }
    private static void scan(int profile, boolean car, boolean shortWrite) throws Exception {
        SystemClock.now = 350; // BluetoothLink's debounce
        BluetoothAdapter.connected = profile;
        BluetoothAdapter.started = BluetoothAdapter.cancelled = Os.written = -1;
        Os.shortWrite = shortWrite;
        Os.ended = false;
        Os.acl = car && profile == 0;
        BluetoothPairing pairing = new BluetoothPairing();
        if (car) pairing.candidate = new BluetoothCarPlay.Candidate();
        BluetoothInquiry.scan(new Context(), new StructPollfd[]{new StructPollfd()}, new BluetoothDiscovery(), pairing, 0);
        check(Context.listener == null);
        check(BluetoothAdapter.started == (profile == 0 ? 350 : -1));
        if (car) {
            check(Os.written >= 3100 && Os.written < 5120);
            check(pairing.candidate.sent != shortWrite);
            if (profile == 0) check(BluetoothAdapter.cancelled < 3100);
        } else if (profile == BluetoothProfile.A2DP) {
            check(Os.written == 350 + 1280);
        } else {
            check(Os.written == -1 && BluetoothAdapter.cancelled >= 5120);
        }
    }
    public static void main(String[] args) throws Exception {
        scan(0, false, false);
        scan(BluetoothProfile.A2DP, false, false);
        android.os.Build.VERSION.SDK_INT = 36;
        scan(0, true, false);
        scan(BluetoothProfile.HEADSET, true, false);
        scan(BluetoothProfile.HEADSET, true, true);
    }
}
"""


class BluetoothInquiryTest(unittest.TestCase):
    def test_guest_deadline(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            for qualified, body in STUBS.items():
                package, name = qualified.rsplit(".", 1)
                base = " extends Exception" if name == "ErrnoException" else ""
                (folder / (name + ".java")).write_text(f"package {package}; public class {name}{base} {{{body}}}\n")
            (folder / "InquiryReplay.java").write_text(DRIVER)
            sources = [PANEL / "BluetoothDiscovery.java", PANEL / "BluetoothInquiry.java"]
            subprocess.run(["javac", "--release", "8", "-Xlint:-options", "-d", tmp,
                            *folder.glob("*.java"), *sources], check=True)
            subprocess.run(["java", "-cp", tmp, "dev.idroid.panel.InquiryReplay"], check=True, timeout=15)
