# SPDX-License-Identifier: GPL-3.0-or-later
"""Replay the panel's CarPlay request lifecycle without Android, a radio or sockets."""

from pathlib import Path
import subprocess
import tempfile
import unittest

from test_wifi_link import PANEL, STUBS as WIFI_STUBS


STUBS = dict(WIFI_STUBS)
del STUBS["dev.idroid.panel.CarPlay"]
STUBS.update({
    "dev.idroid.panel.Device": """
        static final Device PHONE = new Device();
        static Device current(android.content.Context c) { return PHONE; }
    """,
    "dev.idroid.panel.BluetoothLink": "static boolean supported(android.content.Context c) { return true; }",
    "dev.idroid.panel.WifiLink": """
        static int announced;
        static void refresh() { announced = CarPlay.requestSession(); }
        static java.io.File socketPath(android.content.Context c) { return new java.io.File("unused"); }
    """,
    "android.os.Looper": "public static Looper getMainLooper() { return new Looper(); }",
    "android.os.Handler": """
        public Handler(Looper looper) {}
        public boolean post(Runnable r) { r.run(); return true; }
        public boolean postDelayed(Runnable r, long delay) { return true; }
        public void removeCallbacks(Runnable r) {}
    """,
    "android.net.wifi.WifiNetworkSpecifier": """
        public static class Builder {
            public Builder setSsid(String s) { return this; }
            public Builder setWpa2Passphrase(String s) { return this; }
            public WifiNetworkSpecifier build() { return new WifiNetworkSpecifier(); }
        }
    """,
    "android.net.Network": "public void bindSocket(java.io.FileDescriptor fd) { throw new AssertionError(); }",
    "android.net.LinkAddress": """
        public java.net.InetAddress getAddress() {
            try { return java.net.InetAddress.getByAddress(new byte[]{(byte)192,0,2,2}); }
            catch (Exception e) { throw new AssertionError(e); }
        }
        public int getPrefixLength() { return 24; }
    """,
    "android.net.LinkProperties": """
        public java.util.List<LinkAddress> getLinkAddresses() {
            return java.util.Collections.singletonList(new LinkAddress());
        }
    """,
    "android.net.LocalServerSocket": """
        public LocalServerSocket(java.io.FileDescriptor fd) throws java.io.IOException {}
        public LocalSocket accept() throws java.io.IOException { throw new java.io.IOException(); }
        public void close() throws java.io.IOException {}
    """,
    "android.system.OsConstants": "public static final int ENOENT=2; public static boolean S_ISSOCK(int m){return false;}",
    "android.system.ErrnoException": "public int errno = OsConstants.ENOENT;",
    "android.system.StructStat": "public int st_mode, st_uid;",
    "android.system.Os": """
        public static StructStat lstat(String p) throws ErrnoException { throw new ErrnoException(); }
        public static StructStat fstat(java.io.FileDescriptor fd) throws ErrnoException { throw new AssertionError(); }
        public static void close(java.io.FileDescriptor fd) throws ErrnoException { throw new AssertionError(); }
    """,
})
STUBS["android.util.Log"] += "public static int i(String t, String s) { return 0; }"
STUBS["android.net.LocalSocket"] += """
    public static final int SOCKET_STREAM = 1;
    public LocalSocket(int type) {}
    public void bind(LocalSocketAddress addr) {}
    public java.io.FileDescriptor getFileDescriptor() { return new java.io.FileDescriptor(); }
    public java.io.FileDescriptor[] getAncillaryFileDescriptors() { return null; }
    public void setSoTimeout(int ms) {}
"""
STUBS["android.net.NetworkCapabilities"] += "public static final int TRANSPORT_VPN=4, NET_CAPABILITY_INTERNET=12;"
STUBS["android.net.NetworkRequest"] = STUBS["android.net.NetworkRequest"].replace(
    "public static class Builder {", """public static class Builder {
        public Builder removeCapability(int c) { return this; }
        public Builder setNetworkSpecifier(android.net.wifi.WifiNetworkSpecifier spec) { return this; }""")
STUBS["android.net.ConnectivityManager"] = STUBS["android.net.ConnectivityManager"].replace(
    "public static class NetworkCallback {", """public static class NetworkCallback {
        public void onUnavailable() {}""") + """
    public int requests;
    public void requestNetwork(NetworkRequest r, NetworkCallback c, android.os.Handler h, int ms) {
        ++requests;
        registerNetworkCallback(r, c);
    }
"""

DRIVER = """package dev.idroid.panel;
import android.content.Context;
import android.net.*;
import android.net.ConnectivityManager.NetworkCallback;

public class RequestReplay {
    static Context app = new Context();
    static ConnectivityManager cm = app.cm;
    static Network wifi = new Network();

    static void check(boolean ok) { if (!ok) throw new AssertionError(); }

    static int select(BluetoothHandoff.Target target) {
        WifiLink.announced = 0;
        target.handoff("test", "test-only", "192.0.2.1", 7000);
        int session = CarPlay.requestSession();
        check(session != 0 && WifiLink.announced == session && cm.registered.isEmpty());
        return session;
    }

    static void ready(NetworkCallback callback) {
        callback.onAvailable(wifi);
        callback.onCapabilitiesChanged(wifi, new NetworkCapabilities());
        callback.onLinkPropertiesChanged(wifi, new LinkProperties());
    }

    public static void main(String[] args) {
        check(CarPlay.requestSession() == 0 && CarPlay.handoffTarget() == null);
        CarPlay.configure(app, true);
        BluetoothHandoff.Target firstBoot = CarPlay.handoffTarget();
        firstBoot.handoff("test", "test-only", null, 0);
        check(CarPlay.requestSession() == 0 && cm.requests == 0);
        BluetoothHandoff.Target first = CarPlay.handoffTarget();
        int cancelled = select(first);
        CarPlay.leave(cancelled);
        CarPlay.approve(cancelled);
        first.handoff("test", "test-only", "192.0.2.1", 7000); // retransmission after cancellation
        check(CarPlay.requestSession() == 0 && cm.requests == 0);

        int pending = select(CarPlay.handoffTarget());
        check(pending != cancelled);
        CarPlay.approve(cancelled);
        CarPlay.leave(cancelled);
        check(cm.requests == 0 && CarPlay.requestSession() == pending);
        CarPlay.approve(pending);
        CarPlay.approve(pending);
        check(cm.requests == 1 && cm.registered.size() == 1);
        NetworkCallback old = cm.callback;
        old.onAvailable(wifi);
        old.onCapabilitiesChanged(wifi, new NetworkCapabilities());
        check(CarPlay.route() == null);
        CarPlay.leave(pending); // still waiting for the first IPv4 address
        check(CarPlay.requestSession() == 0 && cm.registered.isEmpty());
        ready(old);
        check(CarPlay.route() == null);

        int next = select(CarPlay.handoffTarget());
        check(next != pending);
        CarPlay.approve(next);
        NetworkCallback current = cm.callback;
        ready(old); // even a reused Android Network must belong to the right callback
        check(CarPlay.route() == null);
        ready(current);
        check(CarPlay.route() != null && CarPlay.route().network == wifi && CarPlay.route().session == next);
        CarPlay.leave(pending);
        CarPlay.approve(pending);
        old.onLost(wifi);
        old.onUnavailable();
        check(cm.requests == 2 && cm.callback == current && CarPlay.route() != null);
        CarPlay.stop();
        check(CarPlay.requestSession() == 0 && cm.registered.isEmpty());
        CarPlay.configure(app, true);
        firstBoot.handoff("test", "test-only", "192.0.2.1", 7000);
        ready(current);
        check(CarPlay.requestSession() == 0 && CarPlay.route() == null && cm.requests == 2);
        CarPlay.stop();
    }
}
"""


class CarPlayRequestTest(unittest.TestCase):
    def test_request_lifecycle(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            base = {"ErrnoException": " extends Exception", "LocalSocket": " implements java.io.Closeable"}
            for qualified, body in STUBS.items():
                package, name = qualified.rsplit(".", 1)
                decl = f"package {package}; public class {name}{base.get(name, '')} {{{body}}}\n"
                (folder / (name + ".java")).write_text(decl)
            (folder / "RequestReplay.java").write_text(DRIVER)
            sources = [PANEL / (name + ".java") for name in
                       ("CarPlay", "CarPlayRoute", "BluetoothHandoff", "LocalSocketInput")]
            subprocess.run(["javac", "--release", "8", "-Xlint:-options", "-d", tmp,
                            *folder.glob("*.java"), *sources], check=True)
            subprocess.run(["java", "-cp", tmp, "dev.idroid.panel.RequestReplay"], check=True, timeout=15)
