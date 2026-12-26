// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.Manifest;
import android.app.Activity;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothClass;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothServerSocket;
import android.bluetooth.BluetoothSocket;
import android.bluetooth.EncryptionStatus;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.net.LocalSocket;
import android.net.MacAddress;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.MessageQueue;
import android.os.SystemClock;

import java.io.Closeable;
import java.io.IOException;
import java.io.OutputStream;
import java.util.Arrays;
import java.util.HashMap;
import java.util.UUID;
import java.util.function.BooleanSupplier;

/** One foreground Classic inquiry, with an optional secure inbound Wireless iAP connection. */
final class BluetoothCarPlay extends BroadcastReceiver {
    // Device role of the Wireless iAP service observed on 24B156. The
    // guest-facing accessory end uses the complementary UUID in BluetoothSink.
    private static final UUID DEVICE = UUID.fromString("00000000-deca-fade-deca-deafdecacafe");
    private static final long REATTACH_WINDOW_MS = 90_000L;
    private static final long PENDING_RETIRE_MS = 1_500L;
    private static volatile Session activeSession;
    private final Activity activity;
    private final LocalSocket controller;
    private final BooleanSupplier acceptAllowed;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Runnable timeout = this::close;
    private final HashMap<BluetoothDevice, Integer> sizes = new HashMap<>();
    private final int generation = Kernel.generation();
    private final long deadline = SystemClock.elapsedRealtime() + BluetoothDiscovery.BondWindow.VISIBLE_SECONDS * 1000L;
    private volatile BluetoothServerSocket server;
    private final BluetoothDiscovery.Incoming<BluetoothSocket> incoming = new BluetoothDiscovery.Incoming<>();
    private volatile boolean closed;
    private boolean registered;

    BluetoothCarPlay(Activity activity, LocalSocket controller) {
        this(activity, controller, activity::hasWindowFocus);
    }

    BluetoothCarPlay(Activity activity, LocalSocket controller, BooleanSupplier acceptAllowed) {
        this.activity = activity;
        this.controller = controller;
        this.acceptAllowed = acceptAllowed;
    }

    boolean active() {
        return !closed && generation == Kernel.generation() && Kernel.carPlayBluetooth()
                && SystemClock.elapsedRealtime() < deadline;
    }

    boolean waitingForSelection() {
        return active() && incoming.pending() != null;
    }

    // Main thread. Register before listening so Android 16 can tell us the
    // negotiated key size. A pre-existing physical connection may not emit
    // this broadcast again. In that case the size stays unknown.
    void listen() {
        try {
            Session live = activeSession;
            if (live != null) {
                if (live.isHandoffSpent()) live.close();
                else live.pauseReconnectListener();
            }
            // This callback belongs to this listener, never a successor
            // that a new controller might already have opened.
            main.getLooper().getQueue().addOnFileDescriptorEventListener(controller.getFileDescriptor(),
                    MessageQueue.OnFileDescriptorEventListener.EVENT_INPUT, (fd, events) -> {
                        close();
                        return 0;
                    });
            BluetoothAdapter adapter = BluetoothLink.adapter(activity);
            if (adapter == null || !adapter.isEnabled()) {
                close();
                return;
            }
            IntentFilter filter = new IntentFilter(BluetoothDevice.ACTION_ENCRYPTION_CHANGE);
            filter.addAction(BluetoothDevice.ACTION_ACL_DISCONNECTED);
            filter.addAction(BluetoothAdapter.ACTION_STATE_CHANGED);
            activity.registerReceiver(this, filter, Manifest.permission.BLUETOOTH_PRIVILEGED,
                    null, Context.RECEIVER_EXPORTED);
            registered = true;
            main.postDelayed(timeout, BluetoothDiscovery.BondWindow.VISIBLE_SECONDS * 1000L);
            new Thread(() -> accept(adapter), "bt-carplay-listen").start();
        } catch (RuntimeException unavailable) {
            close();
        }
    }

    private void accept(BluetoothAdapter adapter) {
        try (BluetoothServerSocket listener = adapter.listenUsingRfcommWithServiceRecord("Wireless iAP", DEVICE)) {
            server = listener;
            if (!active()) return;
            while (active()) {
                BluetoothSocket incoming = listener.accept();
                if (incoming == null) break;
                if (!main.post(() -> offer(incoming))) release(incoming);
            }
        } catch (IOException | RuntimeException unavailable) {
            if (active()) main.post(this::close);
        }
    }

    private static boolean bonded(BluetoothSocket s) {
        BluetoothDevice peer = s.getRemoteDevice();
        return s.isConnected() && s.getConnectionType() == BluetoothSocket.TYPE_RFCOMM
                && peer != null && peer.getBondState() == BluetoothDevice.BOND_BONDED
                && (Build.VERSION.SDK_INT < 37 || peer.getBondStatus(BluetoothDevice.TRANSPORT_BREDR) != null);
    }

    private void offer(BluetoothSocket socket) {
        try {
            if (active() && acceptAllowed.getAsBoolean() && BluetoothLink.permitted(activity) && bonded(socket)) {
                Session live = activeSession;
                BluetoothDevice peer = socket.getRemoteDevice();
                if (live != null && peer != null && peer.equals(live.peer)) {
                    if (live.isHandoffSpent()) {
                        // The previous session's one-shot Wi-Fi handoff is already spent and
                        // no Wi-Fi request or route remains active; retire it so this fresh
                        // inquiry goes through normal guest selection with a fresh target.
                        live.close();
                    } else if (live.tryReattach(socket, sizes.getOrDefault(peer, 0))) {
                        return;
                    }
                }
                release(incoming.replace(socket));
                return;
            }
        } catch (RuntimeException unavailable) { }
        release(socket);
    }

    // The scan worker can report just the incoming accessory. It never
    // enumerates Android's other bonds or opens a physical connection.
    final class Candidate {
        final BluetoothSocket socket;
        final byte[] record;

        Candidate(BluetoothSocket socket, byte[] record) {
            this.socket = socket;
            this.record = record;
        }

        void reported() {
            incoming.reported(socket, SystemClock.elapsedRealtime());
        }
    }

    Candidate candidate() {
        BluetoothSocket socket = incoming.pending();
        if (socket == null || !active() || !bonded(socket)) return null;
        BluetoothDevice device = socket.getRemoteDevice();
        BluetoothClass cls = device.getBluetoothClass();
        if (cls == null) return null;
        byte[] record = BluetoothDiscovery.accessory(MacAddress.fromString(device.getAddress()).toByteArray(),
                BluetoothInquiry.deviceClass(cls), 0, device.getName());
        return record == null ? null : new Candidate(socket, record);
    }

    // Main thread. BluetoothPairing checks the guest's foreground input and
    // requires an existing guest association or its normal SSP confirmation.
    Session take(BluetoothDiscovery.AudioPeers<?> taps, byte[] request, long now) {
        BluetoothSocket socket = incoming.selected(taps, request, now);
        if (socket == null || !active() || !BluetoothLink.permitted(activity)) return null;
        BluetoothDevice peer = socket.getRemoteDevice();
        if (!Arrays.equals(MacAddress.fromString(peer.getAddress()).toByteArray(),
                Arrays.copyOfRange(request, 1, 7)) || !bonded(socket)) return null;
        incoming.replace(null);
        Session result = new Session(activity, socket, sizes.getOrDefault(peer, 0));
        close();
        return result;
    }

    @Override public void onReceive(Context context, Intent intent) {
        if (!active()) return;
        if (BluetoothAdapter.ACTION_STATE_CHANGED.equals(intent.getAction())) {
            close();
            return;
        }
        BluetoothDevice peer = intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE);
        if (peer == null || intent.getIntExtra(BluetoothDevice.EXTRA_TRANSPORT, BluetoothDevice.TRANSPORT_AUTO)
                != BluetoothDevice.TRANSPORT_BREDR) return;
        if (BluetoothDevice.ACTION_ENCRYPTION_CHANGE.equals(intent.getAction())
                && intent.getBooleanExtra(BluetoothDevice.EXTRA_ENCRYPTION_ENABLED, false)
                && intent.getIntExtra(BluetoothDevice.EXTRA_ENCRYPTION_STATUS, -1) == 0) {
            int size = intent.getIntExtra(BluetoothDevice.EXTRA_KEY_SIZE, 0);
            if (sizes.size() < 16 || sizes.containsKey(peer)) sizes.put(peer, size);
        } else {
            sizes.remove(peer);
            BluetoothSocket pending = incoming.pending();
            if (pending != null && peer.equals(pending.getRemoteDevice())) release(incoming.replace(null));
        }
    }

    void close() {
        if (closed) return;
        closed = true;
        main.getLooper().getQueue().removeOnFileDescriptorEventListener(controller.getFileDescriptor());
        release(controller);
        main.removeCallbacks(timeout);
        if (registered) activity.unregisterReceiver(this);
        release(server);
        release(incoming.replace(null));
        sizes.clear();
        Session live = activeSession;
        if (live != null) live.ensureReconnectListener();
    }

    private static void release(Closeable socket) {
        if (socket != null) try { socket.close(); } catch (IOException ignored) { }
    }

    // One selected car session. Keeps the virtual ACL alive while Wi-Fi CarPlay is
    // active (or during a brief RFCOMM reconnect window), keeps a bounded foreground
    // listener restricted to the selected bonded peer so replacements arrive without a
    // second inquiry, and binds each Accessory handle to its own socket.
    static final class Session implements BluetoothRfcomm.Factory {
        final BluetoothDevice peer;
        private final Activity activity;
        private final Handler main = new Handler(Looper.getMainLooper());
        private final int generation = Kernel.generation();
        private final Object stateLock = new Object();
        private final Object listenerLock = new Object();
        private final BluetoothHandoff.Target handoffTarget = CarPlay.handoffTarget();
        private BluetoothSocket socket;
        private int observedSize;
        private BluetoothSocket pendingSocket;
        private int pendingObservedSize;
        private long pendingRetireAt;
        private long openBy = SystemClock.elapsedRealtime() + 30_000;
        private long reattachUntil;
        private volatile boolean closed;
        private boolean reattachNeeded;
        private BluetoothRfcomm.Reader reader;
        private int openCount;
        private BluetoothServerSocket reconnectServer;
        private long reconnectGeneration;
        private volatile boolean reconnectPaused;
        private boolean reconnectStarting;
        private BroadcastReceiver reconnectReceiver;
        private int nextObservedSize;

        Session(Activity activity, BluetoothSocket socket, int observedSize) {
            this.activity = activity;
            this.socket = socket;
            this.peer = socket.getRemoteDevice();
            this.observedSize = observedSize;
        }

        boolean joining() {
            return !closed && handoffTarget != null && handoffTarget.joining();
        }

        private boolean isHandoffSpentLocked() {
            return handoffTarget != null && handoffTarget.requested() && !joining()
                    && CarPlay.route() == null && CarPlay.requestSession() == 0;
        }

        boolean isHandoffSpent() {
            synchronized (stateLock) {
                return !closed && isHandoffSpentLocked();
            }
        }

        void attachOwner() {
            activeSession = this;
            main.post(this::ensureReconnectListener);
        }

        private void detachOwner() {
            if (activeSession == this) activeSession = null;
        }

        void pauseReconnectListener() {
            reconnectPaused = true;
            main.post(this::stopReconnectListenerLocked);
        }

        void ensureReconnectListener() {
            reconnectPaused = false;
            main.post(this::startReconnectListenerLocked);
        }

        private boolean reconnectEligible() {
            return !closed && !reconnectPaused && activeSession == this && activity != null
                    && generation == Kernel.generation() && Kernel.carPlayBluetooth()
                    && BluetoothLink.permitted(activity)
                    && !isHandoffSpent()
                    && (activity.hasWindowFocus() || joining());
        }

        private void startReconnectListenerLocked() {
            if (!reconnectEligible()) return;
            final long myGen;
            synchronized (listenerLock) {
                if (reconnectServer != null || reconnectStarting) return;
                myGen = ++reconnectGeneration;
                reconnectStarting = true;
            }
            BluetoothAdapter adapter = BluetoothLink.adapter(activity);
            if (adapter == null || !adapter.isEnabled()) {
                synchronized (listenerLock) {
                    if (reconnectGeneration == myGen) reconnectStarting = false;
                }
                return;
            }
            try {
                if (reconnectReceiver == null) {
                    BroadcastReceiver rx = new BroadcastReceiver() {
                        @Override public void onReceive(Context context, Intent intent) {
                            if (closed) return;
                            if (BluetoothAdapter.ACTION_STATE_CHANGED.equals(intent.getAction())) {
                                if (intent.getIntExtra(BluetoothAdapter.EXTRA_STATE, BluetoothAdapter.STATE_OFF)
                                        != BluetoothAdapter.STATE_ON) {
                                    stopReconnectListenerLocked();
                                }
                                return;
                            }
                            BluetoothDevice dev = intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE);
                            if (dev == null || !dev.equals(peer)
                                    || intent.getIntExtra(BluetoothDevice.EXTRA_TRANSPORT,
                                            BluetoothDevice.TRANSPORT_AUTO) != BluetoothDevice.TRANSPORT_BREDR) {
                                return;
                            }
                            if (BluetoothDevice.ACTION_ENCRYPTION_CHANGE.equals(intent.getAction())
                                    && intent.getBooleanExtra(BluetoothDevice.EXTRA_ENCRYPTION_ENABLED, false)
                                    && intent.getIntExtra(BluetoothDevice.EXTRA_ENCRYPTION_STATUS, -1) == 0) {
                                nextObservedSize = intent.getIntExtra(BluetoothDevice.EXTRA_KEY_SIZE, 0);
                            } else {
                                nextObservedSize = 0;
                            }
                        }
                    };
                    IntentFilter filter = new IntentFilter(BluetoothDevice.ACTION_ENCRYPTION_CHANGE);
                    filter.addAction(BluetoothDevice.ACTION_ACL_DISCONNECTED);
                    filter.addAction(BluetoothAdapter.ACTION_STATE_CHANGED);
                    activity.registerReceiver(rx, filter, Manifest.permission.BLUETOOTH_PRIVILEGED,
                            null, Context.RECEIVER_EXPORTED);
                    reconnectReceiver = rx;
                }
                new Thread(() -> acceptReconnect(adapter, myGen), "bt-carplay-reattach").start();
            } catch (RuntimeException unavailable) {
                stopReconnectListenerLocked();
            }
        }

        private void acceptReconnect(BluetoothAdapter adapter, long myGen) {
            BluetoothServerSocket listener = null;
            try {
                listener = adapter.listenUsingRfcommWithServiceRecord("Wireless iAP", DEVICE);
                synchronized (listenerLock) {
                    if (reconnectGeneration != myGen || !reconnectEligible()) return;
                    reconnectServer = listener;
                }
                while (true) {
                    synchronized (listenerLock) {
                        if (reconnectGeneration != myGen || !reconnectEligible()) return;
                    }
                    BluetoothSocket next = listener.accept();
                    if (next == null) break;
                    if (!main.post(() -> handleReconnectSocket(next))) release(next);
                }
            } catch (IOException | RuntimeException unavailable) {
                // Listener closed or adapter toggled; next disconnect/inquiry may rearm if eligible.
            } finally {
                release(listener);
                synchronized (listenerLock) {
                    if (reconnectGeneration == myGen) {
                        if (reconnectServer == listener) reconnectServer = null;
                        reconnectStarting = false;
                    }
                }
            }
        }

        private void handleReconnectSocket(BluetoothSocket next) {
            try {
                if (reconnectEligible() && tryReattach(next, nextObservedSize)) return;
            } catch (RuntimeException unavailable) { }
            release(next);
        }

        private void stopReconnectListenerLocked() {
            BluetoothServerSocket srv;
            synchronized (listenerLock) {
                ++reconnectGeneration;
                reconnectStarting = false;
                srv = reconnectServer;
                reconnectServer = null;
            }
            release(srv);
            BroadcastReceiver rx = reconnectReceiver;
            reconnectReceiver = null;
            if (rx != null && activity != null) {
                try { activity.unregisterReceiver(rx); } catch (RuntimeException ignored) { }
            }
            nextObservedSize = 0;
        }

        private static boolean validMetadata(BluetoothDevice remote, int nextKeySize) {
            if (Build.VERSION.SDK_INT >= 37) {
                EncryptionStatus status = remote.getEncryptionStatus(BluetoothDevice.TRANSPORT_BREDR);
                if (status == null || status.getAlgorithm() == BluetoothDevice.ENCRYPTION_ALGORITHM_NONE
                        || status.getAlgorithm() == BluetoothDevice.ENCRYPTION_ALGORITHM_UNKNOWN)
                    return false;
                int size = status.getKeySize();
                return size >= 7 && size <= 16;
            }
            return nextKeySize == 0 || (nextKeySize >= 7 && nextKeySize <= 16);
        }

        boolean tryReattach(BluetoothSocket nextSocket, int nextKeySize) {
            if (nextSocket == null || !bonded(nextSocket)) return false;
            BluetoothDevice remote = nextSocket.getRemoteDevice();
            if (remote == null || !remote.equals(peer) || !validMetadata(remote, nextKeySize)) return false;
            BluetoothSocket old = null;
            synchronized (stateLock) {
                if (closed || isHandoffSpentLocked()) return false;
                if (reader != null || pendingSocket != null) {
                    // Stage the replacement for the output worker so any final bytes from
                    // the retiring reader (such as CarPlayStartSession) drain into its
                    // original GuestPort and BluetoothHandoff until EOF (or a bounded
                    // deadline), and always let a newer replacement supersede an older
                    // staged socket even while the retiring reader is mid-disconnect.
                    old = pendingSocket;
                    pendingSocket = nextSocket;
                    pendingObservedSize = nextKeySize;
                    if (old == null && reader != null) {
                        pendingRetireAt = SystemClock.elapsedRealtime() + PENDING_RETIRE_MS;
                    }
                } else {
                    old = socket;
                    socket = nextSocket;
                    observedSize = nextKeySize;
                    openBy = SystemClock.elapsedRealtime() + 30_000;
                    reattachUntil = 0;
                    reattachNeeded = true;
                }
            }
            if (old != null && old != nextSocket) release(old);
            return true;
        }

        boolean consumeReattachNeeded() {
            synchronized (stateLock) {
                if (!reattachNeeded) return false;
                reattachNeeded = false;
                return true;
            }
        }

        // Fast cached socket check for poll-timeout selection without repeating Android bond IPC.
        boolean hasAttachedSocket() {
            synchronized (stateLock) {
                return !closed && (socket != null || pendingSocket != null);
            }
        }

        // A connected socket accepted by listenUsingRfcommWithServiceRecord
        // is secure. -1 rejects a lost link or invalid metadata, 0 means the
        // public API did not supply the size, never an invented value.
        int keySize() {
            synchronized (stateLock) {
                if (closed) return -1;
                long now = SystemClock.elapsedRealtime();
                boolean usePending;
                if (reattachUntil > 0) {
                    if (peer == null || peer.getBondState() != BluetoothDevice.BOND_BONDED) return -1;
                    if (Build.VERSION.SDK_INT >= 37 && peer.getBondStatus(BluetoothDevice.TRANSPORT_BREDR) == null)
                        return -1;
                    if (joining() || CarPlay.route() != null || CarPlay.requestSession() != 0) {
                        reattachUntil = now + REATTACH_WINDOW_MS;
                    } else if (isHandoffSpentLocked() && socket == null && pendingSocket == null) {
                        return -1;
                    } else if (now >= reattachUntil) {
                        return -1;
                    }
                    // No live RFCOMM channel is attached during the reattach wait; live
                    // encryption is re-verified in tryReattach(), keySize(), and open() once
                    // a replacement socket arrives.
                    return observedSize >= 7 && observedSize <= 16 ? observedSize : 0;
                } else {
                    usePending = pendingSocket != null && bonded(pendingSocket);
                    BluetoothSocket active = usePending ? pendingSocket : socket;
                    if (active == null || (reader == null && active == socket && now >= openBy)
                            || (!usePending && !bonded(active)))
                        return -1;
                }
                int size = usePending ? pendingObservedSize : observedSize;
                if (Build.VERSION.SDK_INT >= 37) {
                    EncryptionStatus status = peer.getEncryptionStatus(BluetoothDevice.TRANSPORT_BREDR);
                    if (status == null || status.getAlgorithm() == BluetoothDevice.ENCRYPTION_ALGORITHM_NONE
                            || status.getAlgorithm() == BluetoothDevice.ENCRYPTION_ALGORITHM_UNKNOWN)
                        return -1;
                    size = status.getKeySize();
                }
                if (size == 0 && Build.VERSION.SDK_INT < 37) return 0;
                return size >= 7 && size <= 16 ? size : -1;
            }
        }

        @Override public BluetoothRfcomm.Accessory open(BluetoothRfcomm.GuestPort toGuest) throws IOException {
            final BluetoothSocket openedSocket;
            final OutputStream openedOutput;
            final int sessionIndex;
            synchronized (stateLock) {
                if (closed || reader != null || socket == null || pendingSocket != null
                        || reattachNeeded || keySize() < 0 || !bonded(socket))
                    throw new IOException("Accessory unavailable");
                openedSocket = socket;
                openedOutput = openedSocket.getOutputStream();
                reattachUntil = 0;
                sessionIndex = ++openCount;
                BluetoothHandoff handoff = handoffTarget == null ? null : new BluetoothHandoff(handoffTarget);
                final boolean[] guestClosed = {false};
                final boolean[] outboundFailed = {false};
                reader = new BluetoothRfcomm.Reader(openedSocket.getInputStream(),
                        new BluetoothRfcomm.GuestPort() {
                    @Override public void send(byte[] data) throws IOException {
                        boolean forwardToGuest;
                        synchronized (stateLock) {
                            if (closed || socket != openedSocket) return;
                            forwardToGuest = !guestClosed[0];
                        }
                        if (forwardToGuest) toGuest.send(data);
                        if (handoff != null && !closed) handoff.accept(data);
                    }
                    @Override public void disconnected() throws IOException {
                        boolean notifyGuest;
                        synchronized (stateLock) {
                            if (socket != openedSocket) return;
                            notifyGuest = !guestClosed[0];
                            guestClosed[0] = true;
                            reader = null;
                            socket = null;
                            if (!closed) reattachUntil = SystemClock.elapsedRealtime() + REATTACH_WINDOW_MS;
                        }
                        release(openedSocket);
                        if (notifyGuest) toGuest.disconnected();
                    }
                });
                new Thread(reader, "bt-carplay-read-" + sessionIndex).start();
                return new BluetoothRfcomm.Accessory() {
                    @Override public void send(byte[] data) throws IOException {
                        synchronized (stateLock) {
                            if (closed || socket != openedSocket || guestClosed[0])
                                throw new IOException("RFCOMM output closed");
                        }
                        try {
                            openedOutput.write(data);
                            openedOutput.flush();
                        } catch (IOException failure) {
                            synchronized (stateLock) {
                                if (socket == openedSocket) outboundFailed[0] = true;
                            }
                            throw failure;
                        }
                    }

                    @Override public void close() {
                        synchronized (stateLock) {
                            if (guestClosed[0]) return;
                            guestClosed[0] = true;
                            if (!closed && socket == openedSocket) {
                                // Separate outbound write failure from reader retirement while a
                                // replacement is already staged: keep the retiring socket open for
                                // bounded draining into BluetoothHandoff until EOF or pendingRetireAt.
                                if (outboundFailed[0] && reader != null && pendingSocket != null) return;
                                reader = null;
                                socket = null;
                                if (reattachUntil == 0)
                                    reattachUntil = SystemClock.elapsedRealtime() + REATTACH_WINDOW_MS;
                            }
                        }
                        release(openedSocket);
                    }
                };
            }
        }

        void pump() throws IOException {
            BluetoothRfcomm.Reader activeReader;
            synchronized (stateLock) {
                if (closed) return;
                activeReader = reader;
            }
            if (activeReader != null) activeReader.pump();
            BluetoothSocket superseded = null;
            BluetoothSocket droppedPending = null;
            synchronized (stateLock) {
                if (closed || pendingSocket == null) return;
                if (reader != null) {
                    if (SystemClock.elapsedRealtime() < pendingRetireAt) return;
                    // Bounded retirement: the retiring socket stayed open past the drain
                    // deadline without reaching EOF; close it now so the replacement runs.
                    superseded = socket;
                    reader = null;
                } else {
                    superseded = socket;
                }
                if (isHandoffSpentLocked()) {
                    socket = null;
                    droppedPending = pendingSocket;
                    pendingSocket = null;
                    pendingObservedSize = 0;
                    pendingRetireAt = 0;
                    reattachNeeded = false;
                } else {
                    socket = pendingSocket;
                    observedSize = pendingObservedSize;
                    pendingSocket = null;
                    pendingObservedSize = 0;
                    pendingRetireAt = 0;
                    openBy = SystemClock.elapsedRealtime() + 30_000;
                    reattachUntil = 0;
                    reattachNeeded = true;
                }
            }
            if (superseded != null) release(superseded);
            if (droppedPending != null) release(droppedPending);
        }

        void close() {
            BluetoothSocket toRelease;
            BluetoothSocket pendingToRelease;
            synchronized (stateLock) {
                if (closed) return;
                closed = true;
                reattachUntil = 0;
                reattachNeeded = false;
                reader = null;
                toRelease = socket;
                socket = null;
                pendingToRelease = pendingSocket;
                pendingSocket = null;
                pendingObservedSize = 0;
                pendingRetireAt = 0;
            }
            if (handoffTarget != null) handoffTarget.cancel();
            detachOwner();
            main.post(this::stopReconnectListenerLocked);
            release(toRelease);
            release(pendingToRelease);
        }
    }
}
