// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.util.ArrayDeque;
import java.util.Arrays;

public final class BluetoothSinkTest implements BluetoothSink.Output {
    private final ArrayDeque<byte[]> replies = new ArrayDeque<>();
    private final BluetoothSink sink;
    private int rate, samples, pauses;
    private BluetoothRfcomm.GuestPort toGuest;
    private byte[] received;
    private int opens, closes;
    private boolean refuse, offline;

    private BluetoothSinkTest(boolean accessory) {
        this(accessory, true);
    }

    private BluetoothSinkTest(boolean accessory, boolean audio) {
        sink = accessory ? new BluetoothSink(this, sender -> {
            toGuest = sender;
            if (refuse) throw new IOException("Accessory unavailable");
            ++opens;
            return new BluetoothRfcomm.Accessory() {
                @Override public void send(byte[] data) throws IOException {
                    if (offline) throw new IOException("Accessory disconnected");
                    received = data;
                }
                @Override public void close() { ++closes; }
            };
        }, audio) : new BluetoothSink(this);
    }

    @Override public void send(byte[] pdu) { replies.add(pdu); }
    @Override public void pause() { ++pauses; }
    @Override public void play(int hz, short[] pcm, int count) {
        rate = hz;
        samples += count;
    }

    private static void check(boolean ok) {
        if (!ok) throw new AssertionError();
    }

    // The sink thread alone sees the ordered chunks, then exactly one EOF.
    private static void reader(int size) throws IOException, InterruptedException {
        byte[] source = new byte[size];
        for (int i = 0; i < size; ++i) source[i] = (byte) (i / 9);
        ByteArrayOutputStream output = new ByteArrayOutputStream();
        Thread owner = Thread.currentThread();
        int[] eof = {0};
        BluetoothRfcomm.Reader worker = new BluetoothRfcomm.Reader(new ByteArrayInputStream(source),
                new BluetoothRfcomm.GuestPort() {
                    public void send(byte[] data) throws IOException {
                        check(Thread.currentThread() == owner && eof[0] == 0);
                        output.write(data);
                    }
                    public void disconnected() {
                        check(Thread.currentThread() == owner);
                        ++eof[0];
                    }
                });
        Thread reader = new Thread(worker);
        reader.start();
        reader.join(5000);
        check(!reader.isAlive() && output.size() == 0 && eof[0] == 0);
        worker.pump();
        worker.pump();
        check(eof[0] == 1 && Arrays.equals(output.toByteArray(), Arrays.copyOf(source, Math.min(size, 32768))));
    }

    private static byte[] bytes(int... values) {
        byte[] b = new byte[values.length];
        for (int i = 0; i < values.length; ++i) b[i] = (byte) values[i];
        return b;
    }

    private static byte[] packet(int cid, byte[] data) {
        byte[] result = Arrays.copyOf(bytes(data.length, data.length >> 8, cid, cid >> 8), data.length + 4);
        System.arraycopy(data, 0, result, 4, data.length);
        return result;
    }

    private void rejects(byte[] packet) {
        try {
            sink.receive(packet);
            throw new AssertionError();
        } catch (IOException expected) { }
    }

    private void send(int cid, int... data) throws IOException {
        sink.receive(packet(cid, bytes(data)));
    }

    private byte[] reply(int cid) {
        byte[] p = replies.remove();
        byte[] data = Arrays.copyOfRange(p, 4, p.length);
        check(Arrays.equals(p, packet(cid, data)));
        return data;
    }

    private void expect(int cid, int... data) {
        check(Arrays.equals(reply(cid), bytes(data)));
    }

    private void open(int local, int psm) throws IOException {
        int low = local + 1;
        send(1, 2,9,4,0, psm,0,low,1);
        expect(1, 3,9,8,0, local,0,low,1,0,0,0,0);
        byte[] cfg = reply(1);
        check(Arrays.equals(cfg, bytes(4,cfg[1],8,0, low,1,0,0,1,2,0xe8,3)));
        send(1, 4,10,8,0, local,0,0,0,1,2,0,3);
        expect(1, 5,10,6,0, low,1,0,0,0,0);
        rejects(packet(local, bytes(0,1)));
        send(1, 5,cfg[1],6,0, local,0,0,0,0,0);
    }

    private void discovery() throws IOException {
        rejects(bytes(2,0,1,0,3));
        rejects(new byte[1005]);
        rejects(packet(1, bytes(2,1,4,0,1,0)));
        rejects(packet(64, bytes(0)));
        send(1, 10,2,2,0,2,0);
        expect(1, 11,2,8,0,2,0,0,0,0,0,0,0);
        send(1, 2,4,4,0, 0x17,0,64,1);
        expect(1, 3,4,8,0, 0,0,64,1,2,0,0,0);
        send(1, 2,5,4,0, 3,0,64,1);
        expect(1, 3,5,8,0, 0,0,64,1,2,0,0,0);
        open(64, 1);
        send(64, 2,0,1,0,8, 0x35,3,0x19,0,3,0,20,0);
        expect(321, 3,0,1,0,5, 0,0,0,0,0);
        send(64, 4,0,2,0,14, 0,1,0,2,3,0, 0x35,5,10,0,0,255,255,0);
        expect(321, 1,0,2,0,2, 0,2);
        send(64, 2,1,3,0,22, 0x35,17,0x1c,
                0,0,0,0,0xde,0xca,0xfa,0xde,0xde,0xca,0xde,0xaf,0xde,0xca,0xca,0xff, 0,1,0);
        expect(321, 1,1,3,0,2, 0,3); // audio-only sink still rejects 128-bit searches
        send(64, 6,0,4,0,15, 0x35,3,0x19,0,3, 3,0, 0x35,5,10,0,0,255,255,0);
        expect(321, 1,0,4,0,2, 0,3);
        send(64, 2,0,5,0,8, 0x35,3,0x19,1,0,0,20,0);
        expect(321, 3,0,5,0,9, 0,1,0,1,0,1,0,1,0);
        send(64, 2,0,6,0,8, 0x35,3,0x19,0x12,0,0,20,0);
        expect(321, 3,0,6,0,5, 0,0,0,0,0);
        send(64, 4,0,7,0,14, 0,1,0,1,3,0, 0x35,5,10,0,0,255,255,0);
        byte[] record = reply(321);
        check(record[0] == 5 && record[2] == 7 && record[4] == record.length - 5
                && record[6] == record.length - 8 && record[7] == 0x35 && record[8] == record.length - 10);
        send(1, 6,11,4,0, 64,0,65,1);
        expect(1, 7,11,4,0, 64,0,65,1);
        rejects(packet(64, bytes(1)));
    }

    private void serialOnly() throws IOException {
        open(64, 1);
        send(64, 2,0,1,0,8, 0x35,3,0x19,0x10,2,0,2,0);
        expect(321, 3,0,1,0,9, 0,1,0,1,0,1,0,2,0);
        send(64, 2,0,2,0,8, 0x35,3,0x19,0x11,0x0b,0,2,0);
        expect(321, 3,0,2,0,5, 0,0,0,0,0);
        send(64, 4,0,3,0,14, 0,1,0,1,3,0, 0x35,5,10,0,0,255,255,0);
        expect(321, 1,0,3,0,2, 0,2);
        send(64, 4,0,4,0,12, 0,1,0,2,0,24, 0x35,3,9,0,4,0);
        expect(321, 5,0,4,0,22, 0,19,0x35,17, 9,0,4,0x35,12, 0x35,3,0x19,1,0, 0x35,5,0x19,0,3,8,1,0);
        send(64, 6,0,5,0,13, 0x35,3,0x19,0,3, 0,24, 0x35,3,9,0,4,0);
        expect(321, 7,0,5,0,24, 0,21,0x35,19,0x35,17, 9,0,4,0x35,12, 0x35,3,0x19,1,0, 0x35,5,0x19,0,3,8,1,0);
        send(64, 4,0,6,0,12, 0,1,0,2,0,24, 0x35,3,10,0,4,0);
        expect(321, 1,0,6,0,2, 0,3); // truncated range
        send(1, 2,5,4,0, 25,0,65,1);
        expect(1, 3,5,8,0, 0,0,65,1,2,0,0,0);
        check(replies.isEmpty());
    }

    private void accept(int id, int local, int remote) throws IOException {
        send(1, 3,id,8,0, 0,0,local,0,1,0,0,0); // Pending, not ready to configure
        check(replies.isEmpty());
        send(1, 3,id,8,0, remote,1,local,0,0,0,0,0);
        byte[] cfg = reply(1);
        check(Arrays.equals(cfg, bytes(4,cfg[1],8,0, remote,1,0,0,1,2,0xe8,3)));
        send(1, 5,cfg[1],6,0, local,0,0,0,0,0);
        check(replies.isEmpty());
        send(1, 4,21,8,0, local,0,0,0,1,2,0,3);
        expect(1, 5,21,6,0, remote,1,0,0,0,0);
    }

    private static byte[] fragment(int id, byte[] data, int more) {
        int extra = more == 0 ? 0 : 1;
        int len = data.length;
        byte[] p = Arrays.copyOf(bytes(7,0,id,0,len+3+extra,0,len), len+8+extra);
        System.arraycopy(data, 0, p, 7, len);
        p[7 + len] = (byte) extra;
        if (extra != 0) p[8 + len] = (byte) more;
        return p;
    }

    private static void refusesSdp(BluetoothRfcommClient client, byte[] response) {
        try {
            client.response(response);
            throw new AssertionError("invalid SDP response accepted");
        } catch (IOException expected) { }
    }

    private void initiate() throws IOException {
        sink.startCarPlayClient();
        expect(1, 2,1,4,0, 1,0,68,0);
        sink.startCarPlayClient();
        rejects(packet(1, bytes(3,2,8,0, 128,1,68,0,0,0,0,0))); // wrong signal ID
        accept(1, 68, 128);
        byte[] query = reply(384);
        check(query.length == 35 && query[0] == 6 && query[2] == 1 && query[23] == (byte) 0xfe);
        byte[] record = bytes(0x36,0,41, 0x35,39,
                9,0,1,0x35,17,0x1c, 0,0,0,0,0xde,0xca,0xfa,0xde,0xde,0xca,0xde,0xaf,0xde,0xca,0xca,0xfe,
                9,0,4,0x35,12, 0x35,3,0x19,1,0, 0x35,5,0x19,0,3,8,14);
        for (int i : new int[]{2, 26, 29, 33, 41, 43}) {
            byte[] bad = record.clone();
            bad[i] = 0;
            BluetoothRfcommClient invalid = new BluetoothRfcommClient();
            invalid.query();
            refusesSdp(invalid, fragment(1, bad, 0));
        }
        rejects(packet(68, fragment(9, record, 0)));
        rejects(packet(68, fragment(1, bytes(), 1)));
        sink.receive(packet(68, fragment(1, Arrays.copyOf(record, 20), 1)));
        query = reply(384);
        check(query.length == 36 && query[2] == 2 && query[34] == 1 && query[35] == 1);
        sink.receive(packet(68, fragment(2, Arrays.copyOfRange(record, 20, record.length), 0)));
        expect(1, 6,3,4,0, 128,1,68,0);
        expect(1, 2,4,4,0, 3,0,67,0);
        send(1, 7,3,4,0, 128,1,68,0);
        accept(4, 67, 129);
        expect(385, 3,0x3f,1,0x1c);
        rejects(packet(67, bytes(1,0x73,1,0xb6))); // wrong direction
        send(67, 3,0x73,1,0xd7);
        expect(385, 3,0xef,21, 0x83,17,28,0xf0,7,0,200,0,0,7, 0x70);
        rejects(packet(67, bytes(1,0xef,21, 0x81,17,30,0xe0,7,0,200,0,0,7, 0xaa)));
        rejects(packet(67, bytes(1,0xef,21, 0x81,17,28,0xe0,7,0,201,0,0,7, 0xaa)));
        rejects(packet(67, bytes(1,0xef,21, 0x81,17,28,0xe0,7,0,200,0,0,8, 0xaa)));
        send(67, 1,0xef,21, 0x81,17,28,0xe0,7,0,200,0,0,0, 0xaa);
        expect(385, 0x73,0x3f,1,0x28);
        check(opens == 0);
        send(67, 0x73,0x73,1,0xe3);
        expect(385, 3,0xef,9, 0xe3,5,0x73,0x8d, 0x70);
        check(opens == 1);
        toGuest.send(bytes(11));
        send(67, 1,0xef,9, 0xe3,5,0x73,0x8d, 0xaa);
        expect(385, 3,0xef,9, 0xe1,5,0x73,0x8d, 0x70);
        send(67, 1,0xef,9, 0xe1,5,0x73,0x8d, 0xaa);
        check(replies.isEmpty()); // no credits yet
        send(67, 0x71,0xff,1,1,0xdd);
        expect(385, 0x73,0xef,3,11,0x1b);
        send(67, 0x71,0xef,3,42,0xc1);
        expect(385, 0x73,0xff,1,1,0x07);
        check(Arrays.equals(received, bytes(42)));
        send(67, 0x71,0x53,1,0xa8);
        expect(385, 0x71,0x73,1,0x82);
        send(67, 1,0x53,1,0x9c);
        expect(385, 1,0x73,1,0xb6);
        check(closes == 1 && replies.isEmpty());

        BluetoothRfcommClient client = new BluetoothRfcommClient();
        client.query();
        check(client.response(fragment(1, bytes(1), 1)) == 0);
        client.query();
        refusesSdp(client, fragment(2, bytes(1), 1)); // repeated continuation
        client = new BluetoothRfcommClient();
        for (int i = 1; i <= 21; ++i) {
            client.query();
            check(client.response(fragment(i, new byte[192], i)) == 0);
        }
        client.query();
        refusesSdp(client, fragment(22, new byte[65], 0)); // over 4096 bytes
    }

    private void accessoryDiscovery() throws IOException {
        open(64, 1);
        // The public browse group contains both services. Respect MaxServiceRecordCount.
        send(64, 2,0,1,0,8, 0x35,3,0x19,0x10,2,0,2,0);
        expect(321, 3,0,1,0,13, 0,2,0,2,0,1,0,1,0,1,0,2,0);
        send(64, 2,0,2,0,8, 0x35,3,0x19,0x10,2,0,1,0);
        expect(321, 3,0,2,0,9, 0,1,0,1,0,1,0,1,0);
        byte[] search = bytes(2,1,3,0,22, 0x35,17,0x1c,
                0,0,0,0,0xde,0xca,0xfa,0xde,0xde,0xca,0xde,0xaf,0xde,0xca,0xca,0xff, 0,1,0);
        sink.receive(packet(64, search));
        expect(321, 3,1,3,0,9, 0,1,0,1,0,1,0,2,0);
        search[23] = (byte) 0xfe; // device UUID, not the accessory
        sink.receive(packet(64, search));
        expect(321, 3,1,3,0,5, 0,0,0,0,0);

        send(64, 4,0,4,0,14, 0,1,0,2,3,0, 0x35,5,10,0,0,255,255,0);
        byte[] record = reply(321);
        check(record[0] == 5 && record[2] == 4 && record[4] == record.length - 5
                && record[6] == record.length - 8 && record[7] == 0x35 && record[8] == record.length - 10);
        check(Arrays.equals(Arrays.copyOfRange(record, 39, 56),
                bytes(9,0,4, 0x35,12, 0x35,3,0x19,1,0, 0x35,5,0x19,0,3,8,1)));
        send(64, 6,0,5,0,15, 0x35,3,0x19,0,3, 3,0, 0x35,5,10,0,0,255,255,0);
        byte[] combined = reply(321);
        check(combined[0] == 7 && combined[2] == 5 && combined[7] == 0x35
                && combined[8] == record.length - 8);
        check(Arrays.equals(Arrays.copyOfRange(combined, 9, combined.length),
                Arrays.copyOfRange(record, 7, record.length)));
        send(64, 6,0,6,0,15, 0x35,3,0x19,0,3, 0,7, 0x35,5,10,0,0,255,255,0);
        expect(321, 1,0,6,0,2, 0,6);
        send(64, 6,0,7,0,15, 0x35,17,0x1c,0,3, 3,0, 0x35,5,10,0,0,255,255,0);
        expect(321, 1,0,7,0,2, 0,3);
    }

    // RFCOMM vectors include the FCS. Negotiate a 200-byte frame and
    // start with no credit to send, as the guest does on 24B156.
    private void openPort() throws IOException {
        send(67, 3,0xef,21, 0x83,17, 2,0xf0,7,0,0,2,0,0, 0x70);
        expect(324, 1,0xef,21, 0x81,17, 2,0xe0,7,0,200,0,0,7, 0xaa);
        send(67, 11,0x3f,1,0x59);
        if (refuse) expect(324, 11,0x1f,1,0x73);
        else expect(324, 11,0x73,1,0x92);
    }

    private static boolean refused(BluetoothRfcomm.Sender sender, byte[] data) {
        try {
            sender.send(data);
            return false;
        } catch (IOException expected) {
            return true;
        }
    }

    private void exchangeStatus() throws IOException {
        send(67, 3,0xef,9, 0xe3,5,11,0x8d, 0x70);
        expect(324, 1,0xef,9, 0xe1,5,11,0x8d, 0xaa);
        expect(324, 1,0xef,9, 0xe3,5,11,0x8d, 0xaa);
    }

    private void accessoryStream() throws IOException, InterruptedException {
        open(67, 3);
        rejects(packet(67, bytes(3,0x3f,1,0))); // invalid FCS
        rejects(packet(67, bytes(3,0xef,21,0x83,17,0x70))); // truncated PN
        send(67, 3,0x3f,1,0x1c);
        expect(324, 3,0x73,1,0xd7);
        send(67, 19,0x3f,1,0x96); // other server channel
        expect(324, 19,0x1f,1,0xbc);
        refuse = true;
        openPort();
        check(opens == 0 && closes == 0 && refused(toGuest, bytes(11)));
        refuse = false;
        openPort();
        send(67, 11,0x3f,1,0x59); // duplicate SABM
        expect(324, 11,0x73,1,0x92);
        check(opens == 1);
        boolean[] rejected = new boolean[1];
        Thread reader = new Thread(() -> rejected[0] = refused(toGuest, bytes(46)));
        reader.start();
        reader.join();
        check(rejected[0]);

        byte[] payload = new byte[202];
        for (int i = 0; i < payload.length; ++i) payload[i] = (byte) i;
        toGuest.send(payload);
        check(refused(toGuest, new byte[65536 - payload.length + 1]));
        // A 200-byte fragment is already queued. Decline a reduction from
        // 768 to 96 bytes and retain the current configuration.
        send(1, 4,21,8,0, 67,0,0,0,1,2,96,0);
        expect(1, 5,21,10,0, 68,1,0,0,1,0,1,2,0,3);
        send(1, 4,22,8,0, 67,0,0,0,1,2,0,3);
        expect(1, 5,22,6,0, 68,1,0,0,0,0);
        rejects(packet(67, bytes(3,0xef,9, 0xe1,5,11,0x8d, 0x70))); // unsolicited MSC reply
        rejects(packet(67, bytes(11,0xef,3,44,0x9a)));
        exchangeStatus();
        rejects(packet(67, bytes(11,0xff,3,1,44,0x86))); // no payload until both sides are ready
        send(67, 11,0xff,1,1,0x86);
        check(received == null && replies.isEmpty()); // credit alone does not complete the exchange
        send(67, 3,0xef,9, 0xe1,5,11,0x8d, 0x70);
        byte[] first = reply(324);
        check(first.length == 205 && first[0] == 9 && first[1] == (byte) 0xef
                && first[2] == (byte) 0x90 && first[3] == 1 && first[204] == 0x40);
        check(Arrays.equals(Arrays.copyOfRange(first, 4, 204), Arrays.copyOf(payload, 200)));
        check(replies.isEmpty());
        send(67, 11,0xff,5, 1,42,43,0x86);
        expect(324, 9,0xef,5,200,201,0x40);
        check(Arrays.equals(received, bytes(42,43)));
        expect(324, 9,0xff,1,1,0x5c); // replenish the guest's credit

        BluetoothRfcomm.Sender old = toGuest;
        old.send(bytes(44)); // held for credit until DISC
        send(67, 11,0x53,1,0xb8);
        expect(324, 11,0x73,1,0x92);
        openPort();
        check(opens == 2 && closes == 1);
        check(refused(old, bytes(45)));
        exchangeStatus();
        send(67, 3,0xef,9, 0xe1,5,11,0x8d, 0x70);
        send(67, 11,0xff,1,1,0x86);
        check(replies.isEmpty()); // no stale payload
        offline = true;
        send(67, 11,0xef,3,44,0x9a);
        expect(324, 9,0x53,1,0xd9);
        send(67, 9,0x73,1,0xf3);
        check(closes == 2 && refused(toGuest, bytes(47)));
        offline = false;
        openPort();
        // The accessory reader reaches EOF while the guest is idle and a
        // reply is queued. Disconnect exactly once, without an audio reset.
        BluetoothRfcomm.GuestPort ended = toGuest;
        ended.send(bytes(48));
        ended.disconnected();
        expect(324, 9,0x53,1,0xd9);
        ended.disconnected();
        check(closes == 3 && refused(ended, bytes(49)) && replies.isEmpty());
        send(67, 9,0x73,1,0xf3);
        openPort();
        ended.disconnected();
        check(opens == 4 && closes == 3 && replies.isEmpty());
        exchangeStatus();
        send(67, 3,0xef,9, 0xe1,5,11,0x8d, 0x70);
        send(67, 11,0xff,1,1,0x86);
        check(replies.isEmpty());
        toGuest.send(bytes(50));
        expect(324, 9,0xef,3,50,0x40);
        send(1, 6,11,4,0, 67,0,68,1);
        expect(1, 7,11,4,0, 67,0,68,1);
        sink.close();
        check(closes == 4 && pauses == 0 && replies.isEmpty());
    }

    // Deterministic scale factors and compressed bits. Tail samples
    // independently checked with FFmpeg's SBC decoder (16-bit PCM).
    private static byte[] frame(boolean joint) {
        byte[] header = bytes(0x9c, joint ? 0xbd : 0xf9, 32, joint ? 104 : 17,
                0x82,0x87,0x54,0x31,0x21,0x98,0x32,0x10,0x21);
        int offset = joint ? 13 : 12;
        byte[] frame = Arrays.copyOf(header, offset + 64);
        if (!joint) System.arraycopy(header, 5, frame, 4, 8);
        for (int i = 0; i < 64; ++i) frame[offset + i] = (byte) (i * 17 + 3);
        return frame;
    }

    private static void decode(boolean joint, int... tail) {
        BluetoothSbc d = new BluetoothSbc(joint ? 44100 : 48000, joint, 2, 53);
        byte[] frame = frame(joint);
        short[] pcm = new short[256];
        check(d.decode(Arrays.copyOf(frame, frame.length - 1), 0, pcm, 0) == -1);
        frame[3] ^= 1;
        check(d.decode(frame, 0, pcm, 0) == -1);
        frame[3] ^= 1;
        check(d.decode(frame, 0, pcm, 0) == frame.length);
        for (int i = 0; i < tail.length; ++i)
            check(Math.abs(pcm[256 - tail.length + i] - tail[i]) <= 3);
    }

    private void stream() throws IOException {
        open(65, 25);
        send(65, 0x10,1);
        expect(322, 0x12,1,4,8);
        send(65, 0x20,12,4);
        expect(322, 0x22,12,1,0,7,6,0,0,0x33,0x15,2,53);
        send(65, 0x30,3,4,8, 1,0,7,6,0,0,0x21,0x15,2,54);
        expect(322, 0x33,3,7,0x29);
        send(65, 0x40,3,4,8, 1,0,7,6,0,0,0x21,0x15,2,53);
        expect(322, 0x42,3);
        send(65, 0x50,6,4);
        expect(322, 0x52,6);
        send(65, 0x60,7,4);
        expect(322, 0x63,7,4,0x31);
        open(66, 25);
        byte[] frame = frame(true);
        byte[] data = new byte[13 + frame.length * 2];
        data[0] = (byte) 0x80;
        data[12] = 2;
        for (int i = 0; i < 2; ++i) System.arraycopy(frame, 0, data, 13 + i * frame.length, frame.length);
        rejects(packet(66, data));
        send(65, 0x70,7,4);
        expect(322, 0x72,7);
        sink.receive(packet(66, data));
        check(samples == 512 && rate == 44100);
        data[12] = 1;
        rejects(packet(66, data));
        data[12] = (byte) 0x82;
        rejects(packet(66, data));
        send(65, 0x80,9,4);
        expect(322, 0x82,9);
        data[12] = 2;
        rejects(packet(66, data));
        check(samples == 512 && pauses == 1);
        send(65, 0x90,8,4);
        expect(322, 0x92,8);
        check(replies.isEmpty());
    }

    public static void main(String[] args) throws IOException, InterruptedException {
        reader(0);
        reader(1537);
        reader(65536); // a stalled owner ends the stream at the queue limit
        decode(true, -517,871,-272,1055,-86,1209,-1,1315,34,1373);
        decode(false, 120,-476,356,-368,532,-303,606,-279,631,-292);
        BluetoothSinkTest test = new BluetoothSinkTest(false);
        test.sink.startCarPlayClient();
        test.discovery();
        test.stream();
        BluetoothSinkTest accessory = new BluetoothSinkTest(true);
        accessory.accessoryDiscovery();
        accessory.accessoryStream();
        accessory.stream();
        BluetoothSinkTest serial = new BluetoothSinkTest(true, false);
        serial.serialOnly();
        serial.accessoryStream();
        new BluetoothSinkTest(true, false).initiate();
        System.out.println("BluetoothSinkTest: ok");
    }
}
