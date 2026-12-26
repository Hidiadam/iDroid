// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.Manifest;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothSocket;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.ParcelUuid;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;

import org.lsposed.hiddenapibypass.HiddenApiBypass;

import java.io.FileDescriptor;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Arrays;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.TimeUnit;

/**
 * Control channel of the Apple headset that plays the guest's audio. The
 * guest exchanges messages with the headset itself, so its model, features
 * and proof of authenticity are always the headset's own. Nothing here
 * interprets, answers or logs a message.
 */
final class BluetoothHeadset implements BluetoothSink.Headset {
    private static final ParcelUuid SERVICE =
            ParcelUuid.fromString("74ec2172-0bad-4d01-8f77-997b2be0722a");
    private static final ParcelUuid DEVICE_ID =
            ParcelUuid.fromString("00001200-0000-1000-8000-00805f9b34fb");
    // Hidden in BluetoothDevice, as is sdpSearch.
    private static final String FOUND = "android.bluetooth.device.action.SDP_RECORD";
    private static final String RECORD = "android.bluetooth.device.extra.SDP_RECORD";
    private static final int LOOKUP_MS = 3000;

    // A headset keeps its identity. Look it up once per run of the app.
    private static BluetoothDevice known;
    private static int[] knownIdentity;

    private final BluetoothDevice device;
    private final int[] identity;
    private final FileDescriptor[] wake;
    private Link link; // owner thread

    private BluetoothHeadset(BluetoothDevice device, int[] identity) throws ErrnoException {
        this.device = device;
        this.identity = identity;
        wake = Os.pipe();
        for (FileDescriptor fd : wake) Os.fcntlInt(fd, OsConstants.F_SETFL, OsConstants.O_NONBLOCK);
    }

    /**
     * Ask Android for the headset's Device ID, for at most three seconds and
     * not on the main thread. Null for any other headset or without an
     * answer. The guest then keeps its ordinary audio sink.
     */
    static synchronized BluetoothHeadset find(Context context, BluetoothDevice device) {
        try {
            ParcelUuid[] services = device.getUuids();
            if (services == null || !Arrays.asList(services).contains(SERVICE)) return null;
            if (!device.equals(known)) {
                int[] identity = lookup(context, device);
                if (identity == null) return null;
                known = device;
                knownIdentity = identity;
            }
            return new BluetoothHeadset(device, knownIdentity);
        } catch (ErrnoException | RuntimeException unavailable) {
            return null;
        }
    }

    private static int[] lookup(Context context, BluetoothDevice device) {
        ArrayBlockingQueue<Object> found = new ArrayBlockingQueue<>(1);
        BroadcastReceiver receiver = new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent intent) {
                Object record = intent.getParcelableExtra(RECORD);
                if (record != null && device.equals(intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE))
                        && DEVICE_ID.equals(intent.getParcelableExtra(BluetoothDevice.EXTRA_UUID)))
                    found.offer(record);
            }
        };
        // Only the Bluetooth service holds this permission.
        context.registerReceiver(receiver, new IntentFilter(FOUND), Manifest.permission.BLUETOOTH_PRIVILEGED, null,
                Context.RECEIVER_EXPORTED);
        try {
            HiddenApiBypass.invoke(BluetoothDevice.class, device, "sdpSearch", DEVICE_ID);
            Object record = found.poll(LOOKUP_MS, TimeUnit.MILLISECONDS);
            if (record == null) return null;
            String[] fields = {"SpecificationId", "VendorIdSource", "VendorId", "ProductId", "Version"};
            int[] identity = new int[fields.length];
            for (int i = 0; i < fields.length; ++i)
                identity[i] = (Integer) HiddenApiBypass.invoke(record.getClass(), record, "get" + fields[i]);
            return identity;
        } catch (InterruptedException stopping) {
            Thread.currentThread().interrupt();
            return null;
        } catch (Exception | LinkageError unavailable) {
            return null; // a different API on this Android version
        } finally {
            context.unregisterReceiver(receiver);
        }
    }

    // Android has no public API for a Classic L2CAP socket. The caller has
    // already verified the bond and the key size of the encrypted link.
    private static BluetoothSocket socket(BluetoothDevice device) throws IOException {
        try {
            return (BluetoothSocket) HiddenApiBypass.invoke(BluetoothDevice.class, device,
                    "createInsecureL2capSocket", BluetoothSink.HEADSET_PSM);
        } catch (Exception | LinkageError unavailable) {
            throw new IOException("No L2CAP socket", unavailable);
        }
    }

    private static void close(BluetoothSocket socket) {
        if (socket == null) return;
        try { socket.close(); }
        catch (IOException | RuntimeException ignored) { }
    }

    /** Readable when pump has something to do. */
    FileDescriptor wake() { return wake[0]; }

    @Override public int[] identity() { return identity; }

    @Override public void open() {
        close();
        link = new Link();
        new Thread(link, "bt-headset").start();
    }

    @Override public void send(byte[] message) {
        // A headset that stopped reading ends this channel, not the audio.
        if (link != null && !link.output.offer(message)) link.end();
    }

    @Override public void close() {
        if (link != null) link.end();
        link = null;
    }

    /** Owner thread, at the end of the guest link. */
    void release() {
        close();
        synchronized (wake) {
            for (FileDescriptor fd : wake) {
                try { Os.close(fd); }
                catch (ErrnoException ignored) { }
            }
        }
    }

    /** Owner thread. Hand the headset's news to the guest in order. */
    void pump(BluetoothSink sink) throws IOException {
        try {
            byte[] drained = new byte[64];
            while (Os.read(wake[0], drained, 0, drained.length) == drained.length) { }
        } catch (ErrnoException empty) {
            if (empty.errno != OsConstants.EAGAIN) throw new IOException(empty);
        }
        Link current = link;
        if (current == null) return;
        boolean ended = current.ended; // before the queue, which it no longer fills
        if (!current.reported) {
            if (!current.connected && !ended) return;
            current.reported = true;
            if (!current.connected) link = null;
            sink.headsetOpened(current.connected);
            if (!current.connected) return;
        }
        byte[] message;
        while (link == current && sink.headsetReady() && (message = current.input.poll()) != null)
            sink.headsetMessage(message);
        if (ended && link == current && current.input.isEmpty()) {
            link = null;
            sink.headsetClosed();
        }
    }

    /** One connection. The guest can open another after this one ends. */
    private final class Link implements Runnable {
        final ArrayBlockingQueue<byte[]> input = new ArrayBlockingQueue<>(64);
        final ArrayBlockingQueue<byte[]> output = new ArrayBlockingQueue<>(64);
        volatile boolean connected, ended;
        boolean reported; // owner thread
        private Thread writer;
        private BluetoothSocket socket;

        @Override public void run() {
            try {
                BluetoothSocket s = socket(device);
                synchronized (this) {
                    socket = s;
                    if (ended) return;
                    writer = Thread.currentThread();
                }
                s.connect();
                connected = true;
                signal();
                new Thread(() -> read(s), "bt-headset-read").start();
                OutputStream out = s.getOutputStream();
                while (!ended) out.write(output.take());
            } catch (IOException | InterruptedException | RuntimeException closed) {
                // Refused, disconnected or no longer wanted.
            } finally {
                end();
            }
        }

        // L2CAP keeps message boundaries. Each read returns one message.
        private void read(BluetoothSocket s) {
            byte[] data = new byte[Math.max(1024, s.getMaxReceivePacketSize())];
            try {
                InputStream in = s.getInputStream();
                for (int n; !ended && (n = in.read(data)) > 0; ) {
                    if (!input.offer(Arrays.copyOf(data, n))) break;
                    signal();
                }
            } catch (IOException | RuntimeException closed) {
                // The headset or the owner closed the channel.
            } finally {
                end();
            }
        }

        void end() {
            BluetoothSocket s;
            synchronized (this) {
                if (ended && socket == null) return;
                ended = true;
                s = socket;
                socket = null;
                if (writer != null && writer != Thread.currentThread()) writer.interrupt();
            }
            BluetoothHeadset.close(s);
            signal();
        }

        private void signal() {
            synchronized (wake) {
                try {
                    if (wake[1].valid()) Os.write(wake[1], new byte[1], 0, 1);
                } catch (ErrnoException | IOException full) {
                    // The owner already has a wakeup waiting.
                }
            }
        }
    }
}
