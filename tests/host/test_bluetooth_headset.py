# SPDX-License-Identifier: GPL-3.0-or-later
"""Run BluetoothHeadset between a simulated Apple headset and the guest-facing sink."""

from pathlib import Path
import subprocess
import tempfile
import unittest


PANEL = Path(__file__).resolve().parents[2] / "app/src/dev/idroid/panel"

STUBS = {
    "android.os.ParcelUuid": """
        private final java.util.UUID id;
        private ParcelUuid(java.util.UUID id) { this.id = id; }
        public static ParcelUuid fromString(String s) { return new ParcelUuid(java.util.UUID.fromString(s)); }
        @Override public boolean equals(Object o) { return o instanceof ParcelUuid && ((ParcelUuid) o).id.equals(id); }
        @Override public int hashCode() { return id.hashCode(); }
    """,
    "android.Manifest": """
        public static class permission { public static final String BLUETOOTH_PRIVILEGED = "privileged"; }
    """,
    "android.content.BroadcastReceiver": "public abstract void onReceive(Context c, Intent i);",
    "android.content.IntentFilter": """
        public final String action;
        public IntentFilter(String action) { this.action = action; }
    """,
    "android.content.Intent": """
        public final java.util.Map<String, Object> extras = new java.util.HashMap<>();
        @SuppressWarnings("unchecked") public <T> T getParcelableExtra(String name) { return (T) extras.get(name); }
    """,
    "android.content.Context": """
        public static final int RECEIVER_EXPORTED = 2;
        public BroadcastReceiver receiver;
        public int registered;
        public Intent registerReceiver(BroadcastReceiver r, IntentFilter f, String permission, Object h, int flags) {
            if (receiver != null || !"privileged".equals(permission) || flags != RECEIVER_EXPORTED
                    || !f.action.equals("android.bluetooth.device.action.SDP_RECORD")) throw new AssertionError();
            receiver = r;
            ++registered;
            return null;
        }
        public void unregisterReceiver(BroadcastReceiver r) {
            if (receiver != r) throw new AssertionError();
            receiver = null;
        }
    """,
    "android.bluetooth.SdpDipRecord": """
        public int getSpecificationId() { return 0x103; }
        public int getVendorIdSource() { return 1; }
        public int getVendorId() { return 0x1234; }
        public int getProductId() { return 0x5678; }
        public int getVersion() { return 0x9abc; }
    """,
    "android.bluetooth.BluetoothDevice": """
        public static final String EXTRA_DEVICE = "device", EXTRA_UUID = "uuid";
        public android.content.Context context;
        public volatile Object record = new SdpDipRecord();
        public void answer(android.os.ParcelUuid uuid, BluetoothDevice device, Object found) {
            android.content.Intent i = new android.content.Intent();
            i.extras.put(EXTRA_DEVICE, device);
            i.extras.put(EXTRA_UUID, uuid);
            if (found != null) i.extras.put("android.bluetooth.device.extra.SDP_RECORD", found);
            context.receiver.onReceive(context, i);
        }
        public boolean sdpSearch(android.os.ParcelUuid uuid) {
            // Answers to other searches come first.
            answer(uuid, new BluetoothDevice(), new Object());
            answer(uuids[0], this, new Object());
            answer(uuid, this, null);
            if (record != null) answer(uuid, this, record);
            return true;
        }
        public android.os.ParcelUuid[] uuids;
        public final java.util.concurrent.BlockingQueue<BluetoothSocket> sockets =
                new java.util.concurrent.LinkedBlockingQueue<>();
        public android.os.ParcelUuid[] getUuids() { return uuids; }
        public BluetoothSocket createInsecureL2capSocket(int psm) {
            BluetoothSocket s = new BluetoothSocket(psm);
            sockets.add(s);
            return s;
        }
    """,
    "android.bluetooth.BluetoothSocket": """
        private static final byte[] END = new byte[0];
        public final int psm;
        public final java.util.concurrent.BlockingQueue<byte[]> toHost =
                new java.util.concurrent.LinkedBlockingQueue<>();
        public final java.util.concurrent.BlockingQueue<byte[]> fromHost =
                new java.util.concurrent.LinkedBlockingQueue<>();
        public final java.util.concurrent.CountDownLatch answered = new java.util.concurrent.CountDownLatch(1);
        public volatile boolean refuse, closed;
        public BluetoothSocket(int psm) { this.psm = psm; }
        public void connect() throws java.io.IOException {
            try { answered.await(); } catch (InterruptedException e) { throw new java.io.IOException(e); }
            if (refuse || closed) throw new java.io.IOException("refused");
        }
        public int getMaxReceivePacketSize() { return 1691; }
        public java.io.InputStream getInputStream() {
            return new java.io.InputStream() {
                @Override public int read() { throw new AssertionError(); }
                @Override public int read(byte[] b) throws java.io.IOException {
                    byte[] p;
                    try { p = toHost.take(); } catch (InterruptedException e) { throw new java.io.IOException(e); }
                    if (p.length == 0) throw new java.io.IOException("closed");
                    if (p.length > b.length) throw new AssertionError("split message");
                    System.arraycopy(p, 0, b, 0, p.length);
                    return p.length;
                }
            };
        }
        public java.io.OutputStream getOutputStream() {
            return new java.io.OutputStream() {
                @Override public void write(int b) { throw new AssertionError(); }
                @Override public void write(byte[] b) { fromHost.add(b.clone()); }
            };
        }
        public void close() throws java.io.IOException { closed = true; answered.countDown(); toHost.add(END); }
    """,
    "org.lsposed.hiddenapibypass.HiddenApiBypass": """
        public static Object invoke(Class<?> c, Object target, String name, Object... args) throws Exception {
            Class<?>[] types = new Class<?>[args.length];
            for (int i = 0; i < args.length; ++i) types[i] = args[i] instanceof Integer ? int.class : args[i].getClass();
            return c.getMethod(name, types).invoke(target, args);
        }
    """,
    "android.system.OsConstants": """
        public static final int EAGAIN = 11, F_SETFL = 4, O_NONBLOCK = 2048;
    """,
    "android.system.ErrnoException": """
        public final int errno;
        public ErrnoException(int errno) { this.errno = errno; }
    """,
    # One pipe at a time, as in one guest link.
    "android.system.Os": """
        public static int waiting, closed;
        public static java.io.FileDescriptor[] pipe() {
            waiting = closed = 0;
            return new java.io.FileDescriptor[]{java.io.FileDescriptor.in, java.io.FileDescriptor.out};
        }
        public static int fcntlInt(java.io.FileDescriptor fd, int cmd, int arg) { return 0; }
        public static synchronized int read(java.io.FileDescriptor fd, byte[] b, int at, int n) throws ErrnoException {
            if (waiting == 0) throw new ErrnoException(OsConstants.EAGAIN);
            int count = Math.min(waiting, n);
            waiting -= count;
            return count;
        }
        public static synchronized int write(java.io.FileDescriptor fd, byte[] b, int at, int n)
                throws ErrnoException, java.io.IOException {
            waiting += n;
            return n;
        }
        public static synchronized void close(java.io.FileDescriptor fd) throws ErrnoException { ++closed; }
    """,
}

DRIVER = """
package dev.idroid.panel;

import android.bluetooth.*;
import android.system.Os;
import java.util.*;
import java.util.concurrent.TimeUnit;

public class HeadsetReplay {
    static final ArrayDeque<byte[]> guest = new ArrayDeque<>();

    static byte[] bytes(int... v) {
        byte[] b = new byte[v.length];
        for (int i = 0; i < v.length; ++i) b[i] = (byte) v[i];
        return b;
    }

    static void check(boolean ok, String what) { if (!ok) throw new AssertionError(what); }

    static byte[] packet(int cid, byte[] data) {
        byte[] p = Arrays.copyOf(bytes(data.length, data.length >> 8, cid, cid >> 8), data.length + 4);
        System.arraycopy(data, 0, p, 4, data.length);
        return p;
    }

    static final android.content.Context context = new android.content.Context();

    static BluetoothDevice device() {
        BluetoothDevice d = new BluetoothDevice();
        d.context = context;
        d.uuids = new android.os.ParcelUuid[]{
                android.os.ParcelUuid.fromString("74ec2172-0bad-4d01-8f77-997b2be0722a")};
        return d;
    }

    static BluetoothSocket socket(BluetoothDevice d) throws Exception {
        BluetoothSocket s = d.sockets.poll(5, TimeUnit.SECONDS);
        check(s != null && s.psm == 0x1001, "control socket");
        return s;
    }

    // As in BluetoothOutput: pump, then wait for news.
    static void until(BluetoothHeadset h, BluetoothSink sink, int packets) throws Exception {
        for (long end = System.nanoTime() + 5_000_000_000L; ; Thread.sleep(1)) {
            h.pump(sink);
            if (guest.size() >= packets) return;
            check(System.nanoTime() < end, "guest got " + guest.size() + " of " + packets);
        }
    }

    static BluetoothSocket connect(BluetoothDevice d, BluetoothHeadset h, BluetoothSink sink, int id) throws Exception {
        sink.receive(packet(1, bytes(2,id,4,0, 1,0x10,69,1)));
        check(guest.remove()[12] == 1, "pending");
        BluetoothSocket s = socket(d);
        h.pump(sink);
        check(guest.isEmpty(), "no answer before the headset's");
        return s;
    }

    static void ready(BluetoothHeadset h, BluetoothSink sink) throws Exception {
        until(h, sink, 2);
        check(guest.remove()[12] == 0, "accepted");
        int id = guest.remove()[5];
        sink.receive(packet(1, bytes(4,9,4,0, 69,0,0,0)));
        sink.receive(packet(1, bytes(5,id,6,0, 69,0,0,0,0,0)));
        guest.clear();
    }

    public static void main(String[] args) throws Exception {
        BluetoothDevice other = new BluetoothDevice();
        check(BluetoothHeadset.find(context, other) == null && context.registered == 0, "other headsets stay untouched");
        BluetoothDevice changed = device();
        changed.record = new Object(); // no such getters on this Android version
        check(BluetoothHeadset.find(context, changed) == null && context.receiver == null, "unknown API");
        BluetoothDevice silent = device();
        silent.record = null;
        long began = System.nanoTime();
        check(BluetoothHeadset.find(context, silent) == null && context.receiver == null
                && System.nanoTime() - began < 4_500_000_000L, "bounded lookup");

        BluetoothDevice d = device();
        BluetoothHeadset h = BluetoothHeadset.find(context, d);
        check(h != null && Arrays.equals(h.identity(), new int[]{0x103, 1, 0x1234, 0x5678, 0x9abc}), "identity");
        int lookups = context.registered;
        BluetoothHeadset again = BluetoothHeadset.find(context, d);
        check(again != null && context.registered == lookups, "one lookup per headset");
        again.release();
        h = BluetoothHeadset.find(context, d);
        BluetoothSink sink = new BluetoothSink(new BluetoothSink.Output() {
            public void send(byte[] pdu) { guest.add(pdu); }
            public void play(int rate, short[] pcm, int count) { }
            public void pause() { }
        }, h);

        BluetoothSocket s = connect(d, h, sink, 1);
        s.refuse = true;
        s.answered.countDown();
        until(h, sink, 1);
        check(guest.remove()[12] == 4 && s.closed, "refusal reaches the guest");

        s = connect(d, h, sink, 2);
        s.answered.countDown();
        s.toHost.add(bytes(1, 2, 3)); // waits until the guest is ready
        ready(h, sink);
        until(h, sink, 1);
        check(Arrays.equals(guest.remove(), packet(325, bytes(1, 2, 3))), "headset to guest");
        byte[] big = new byte[600];
        Arrays.fill(big, (byte) 9);
        for (int i = 0; i < 3; ++i) {
            big[0] = (byte) i;
            sink.receive(packet(69, big));
            check(Arrays.equals(s.fromHost.poll(5, TimeUnit.SECONDS), big), "guest to headset, in order");
        }
        s.toHost.add(bytes(4));
        s.close(); // the headset goes away after its last message
        until(h, sink, 2);
        check(guest.remove()[4] == 4, "last message first");
        byte[] end = guest.remove();
        check(end[4] == 6, "disconnected");
        sink.receive(packet(1, bytes(7,end[5],4,0, 69,1,69,0)));

        s = connect(d, h, sink, 3);
        s.answered.countDown();
        ready(h, sink);
        sink.receive(packet(1, bytes(6,40,4,0, 69,0,69,1)));
        check(guest.remove()[4] == 7 && s.closed, "guest hangs up");
        h.pump(sink);
        s = connect(d, h, sink, 4); // still connecting when the link ends
        sink.close();
        h.release();
        check(s.closed && Os.closed == 2 && guest.isEmpty(), "everything is released");
        System.out.println("HeadsetReplay: ok");
    }
}
"""


class BluetoothHeadsetTest(unittest.TestCase):
    def test_relay(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            base = {"ErrnoException": " extends Exception"}
            abstract = {"BroadcastReceiver"}
            for qualified, body in STUBS.items():
                package, name = qualified.rsplit(".", 1)
                decl = f"package {package}; public {'abstract ' * (name in abstract)}class {name}{base.get(name, '')} {{{body}}}\n"
                (folder / (name + ".java")).write_text(decl)
            (folder / "HeadsetReplay.java").write_text(DRIVER)
            sources = [PANEL / (name + ".java") for name in
                       ("BluetoothHeadset", "BluetoothSink", "BluetoothSbc",
                        "BluetoothRfcomm", "BluetoothRfcommClient")]
            subprocess.run(["javac", "--release", "8", "-Xlint:-options", "-d", tmp,
                            *folder.glob("*.java"), *sources], check=True)
            subprocess.run(["java", "-cp", tmp, "dev.idroid.panel.HeadsetReplay"], check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
