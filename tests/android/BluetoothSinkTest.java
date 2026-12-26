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

    private static final byte[] CONTROL_UUID = bytes(
            0x74,0xec,0x21,0x72, 0x0b,0xad,0x4d,0x01, 0x8f,0x77,0x99,0x7b, 0x2b,0xe0,0x72,0x2a);

    private static final class Headset implements BluetoothSink.Headset {
        int opens, closes;
        byte[] sent;
        @Override public int[] identity() { return new int[]{0x103, 1, 0x1234, 0x5678, 0x9abc}; } // made up
        @Override public void open() { ++opens; }
        @Override public void send(byte[] message) { sent = message; }
        @Override public void close() { ++closes; }
    }

    private BluetoothSinkTest(Headset headset) { sink = new BluetoothSink(this, headset); }

    private static byte[] join(byte[]... parts) {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        for (byte[] part : parts) out.write(part, 0, part.length);
        return out.toByteArray();
    }

    private void headsetRecords() throws IOException {
        open(64, 1);
        send(64, 2,0,1,0,8, 0x35,3,0x19,0x12,0,0,20,0);
        expect(321, 3,0,1,0,9, 0,1,0,1, 0,1,0,3, 0);
        send(64, 4,0,2,0,14, 0,1,0,3,3,0, 0x35,5,10,0,0,255,255,0);
        expect(321, 5,0,2,0,64, 0,61,0x35,59, 9,0,0,10,0,1,0,3, 9,0,1,0x35,3,0x19,0x12,0,
                9,0,5,0x35,3,0x19,0x10,2, 9,2,0,9,1,3, 9,2,1,9,0x12,0x34, 9,2,2,9,0x56,0x78,
                9,2,3,9,0x9a,0xbc, 9,2,4,0x28,1, 9,2,5,9,0,1, 0);
        send(64, 4,0,3,0,15, 0,1,0,3,3,0, 0x35,6,9,2,1,9,2,2,0);
        expect(321, 5,0,3,0,17, 0,14,0x35,12, 9,2,1,9,0x12,0x34, 9,2,2,9,0x56,0x78, 0);
        sink.receive(packet(64, join(bytes(2,0,4,0,22, 0x35,17,0x1c), CONTROL_UUID, bytes(0,20,0))));
        expect(321, 3,0,4,0,9, 0,1,0,1, 0,1,0,4, 0);
        sink.receive(packet(64, join(bytes(6,0,5,0,27, 0x35,17,0x1c), CONTROL_UUID,
                bytes(3,0, 0x35,3,9,0,4, 0))));
        expect(321, 7,0,5,0,20, 0,17,0x35,15,0x35,13, 9,0,4,0x35,8, 0x35,6,0x19,1,0,9,0x10,1, 0);
    }

    private void acceptHeadset(int id) throws IOException {
        send(1, 2,id,4,0, 1,0x10,69,1);
        expect(1, 3,id,8,0, 69,0,69,1,1,0,0,0); // pending until the headset answers
        check(!sink.headsetReady());
        sink.headsetOpened(true);
        expect(1, 3,id,8,0, 69,0,69,1,0,0,0,0);
        byte[] cfg = reply(1);
        check(Arrays.equals(cfg, bytes(4,cfg[1],8,0, 69,1,0,0,1,2,0xe8,3)));
        send(1, 4,10,8,0, 69,0,0,0,1,2,0,2);
        expect(1, 5,10,6,0, 69,1,0,0,0,0);
        send(1, 5,cfg[1],6,0, 69,0,0,0,0,0);
        check(sink.headsetReady() && replies.isEmpty());
    }

    private void headsetChannel(Headset headset) throws IOException {
        send(1, 2,30,4,0, 1,0x10,69,1);
        expect(1, 3,30,8,0, 69,0,69,1,1,0,0,0);
        rejects(packet(69, bytes(1)));
        rejects(packet(1, bytes(4,9,4,0, 69,0,0,0))); // not accepted yet
        sink.headsetOpened(false);
        expect(1, 3,30,8,0, 0,0,69,1,4,0,0,0);
        send(1, 2,31,4,0, 1,0x10,69,1);
        expect(1, 3,31,8,0, 69,0,69,1,1,0,0,0);
        send(1, 6,32,4,0, 69,0,69,1); // the guest gives up first
        expect(1, 7,32,4,0, 69,0,69,1);
        check(headset.opens == 2 && headset.closes == 1);
        sink.headsetOpened(true);
        check(replies.isEmpty());

        acceptHeadset(33);
        byte[] message = new byte[512];
        for (int i = 0; i < message.length; ++i) message[i] = (byte) (i / 3);
        sink.receive(packet(69, message));
        check(Arrays.equals(headset.sent, message));
        sink.headsetMessage(message);
        check(Arrays.equals(reply(325), message));
        send(1, 2,34,4,0, 1,0x10,70,1); // one channel at a time
        expect(1, 3,34,8,0, 0,0,70,1,4,0,0,0);

        // The headset hangs up. Late guest messages do not end the audio link.
        sink.headsetClosed();
        byte[] end = reply(1);
        check(Arrays.equals(end, bytes(6,end[1],4,0, 69,1,69,0)));
        headset.sent = null;
        send(69, 1,2,3);
        sink.headsetClosed();
        check(headset.sent == null && replies.isEmpty() && !sink.headsetReady());
        send(1, 7,end[1],4,0, 69,1,69,0);

        acceptHeadset(35);
        int before = headset.closes;
        sink.headsetMessage(new byte[513]); // more than the guest can receive
        end = reply(1);
        check(end[0] == 6 && headset.closes == before + 1);
        send(1, 6,36,4,0, 69,0,69,1); // crossed disconnection
        expect(1, 7,36,4,0, 69,0,69,1);
        send(1, 7,end[1],4,0, 69,1,69,0);
        check(replies.isEmpty() && pauses == 0);
        acceptHeadset(37);
    }

    private static final byte[] GUEST_CONTROL_UUID = bytes(
            0x1f,0xf3,0x19,0x36, 0x57,0x2e,0x4b,0x36, 0xa2,0xbf,0xb2,0x40, 0x9b,0x1a,0xa6,0xf4);

    private static byte[] guestControl(int psm) {
        return join(bytes(0x35,37, 0x35,35, 9,0,1,0x35,17,0x1c), GUEST_CONTROL_UUID,
                bytes(9,0,4,0x35,8, 0x35,6,0x19,1,0,9,psm >> 8,psm));
    }

    private void findGuestControl(byte[] answer) throws IOException {
        sink.startHeadset();
        expect(1, 2,1,4,0, 1,0,68,0);
        sink.startHeadset(); // only once
        accept(1, 68, 128);
        check(Arrays.equals(reply(384), join(bytes(6,0,1,0,30, 0x35,17,0x1c), GUEST_CONTROL_UUID,
                bytes(0,192, 0x35,6,9,0,1,9,0,4, 0))));
        sink.receive(packet(68, answer));
        expect(1, 6,3,4,0, 128,1,68,0);
        send(1, 7,3,4,0, 128,1,68,0);
        check(replies.isEmpty());
    }

    private static void connectsToGuest() throws IOException {
        Headset real = new Headset();
        BluetoothSinkTest test = new BluetoothSinkTest(real);
        test.findGuestControl(fragment(1, guestControl(0x100d), 0));
        check(real.opens == 1);
        test.send(1, 2,31,4,0, 1,0x10,69,1); // the guest's own attempt comes too late
        test.expect(1, 3,31,8,0, 0,0,69,1,4,0,0,0);
        test.sink.headsetOpened(true);
        test.expect(1, 2,4,4,0, 0x0d,0x10,69,0);
        check(!test.sink.headsetReady());
        test.accept(4, 69, 129);
        check(test.sink.headsetReady());
        test.send(69, 1,2,3);
        check(Arrays.equals(real.sent, bytes(1,2,3)));
        test.sink.headsetMessage(bytes(4,5));
        test.expect(385, 4,5);
        test.sink.headsetClosed();
        test.expect(1, 6,6,4,0, 129,1,69,0);
        test.send(1, 7,6,4,0, 129,1,69,0);
        test.acceptHeadset(33); // the guest can still open one itself

        real = new Headset();
        test = new BluetoothSinkTest(real);
        test.findGuestControl(fragment(1, bytes(0x35,0), 0)); // no such service
        check(real.opens == 0);
        test.acceptHeadset(33);

        real = new Headset();
        test = new BluetoothSinkTest(real);
        test.findGuestControl(fragment(1, guestControl(0x100d), 0));
        test.sink.headsetOpened(false); // the headset refuses: the guest is not asked
        check(test.replies.isEmpty());
        test.acceptHeadset(33);

        real = new Headset();
        test = new BluetoothSinkTest(real);
        test.findGuestControl(fragment(1, guestControl(0x100d), 0));
        test.sink.headsetOpened(true);
        test.expect(1, 2,4,4,0, 0x0d,0x10,69,0);
        test.send(1, 3,4,8,0, 0,0,69,0,2,0,0,0); // the guest refuses
        check(real.closes == 1 && test.replies.isEmpty());

        real = new Headset();
        test = new BluetoothSinkTest(real);
        test.findGuestControl(fragment(1, guestControl(0x100d), 0));
        test.sink.headsetOpened(true);
        test.expect(1, 2,4,4,0, 0x0d,0x10,69,0);
        test.sink.headsetClosed(); // the headset goes away before the guest answers
        check(test.replies.isEmpty());
        test.send(1, 3,4,8,0, 129,1,69,0,0,0,0,0);
        check(test.reply(1)[0] == 4);
        test.expect(1, 6,6,4,0, 129,1,69,0);

        for (int psm : new int[]{0x19, 0x100c, 0x110d}) {
            BluetoothRfcommClient invalid = new BluetoothRfcommClient(GUEST_CONTROL_UUID, false);
            invalid.query();
            refusesSdp(invalid, fragment(1, guestControl(psm), 0));
        }
    }

    private static void pace() {
        BluetoothPace pace = new BluetoothPace(48000);
        short[] pcm = new short[2 * 1920];
        Arrays.fill(pcm, (short) 1000);
        check(pace.play(pcm, pcm.length, 14400) && pcm[pcm.length - 1] == 1000); // 300 ms is fine
        check(pace.play(pcm, pcm.length, 14401)); // too late: fade out, then skip
        check(pcm[0] == 1000 && pcm[pcm.length - 1] == 0 && pcm[pcm.length - 100] < 1000);
        check(!pace.play(pcm, pcm.length, 14000) && !pace.play(pcm, pcm.length, pace.keep + 1));
        Arrays.fill(pcm, (short) 1000);
        check(pace.play(pcm, pcm.length, pace.keep)); // fade in again
        check(pcm[0] == 0 && pcm[1] == 0 && pcm[200] > 0 && pcm[200] < 1000 && pcm[pcm.length - 1] == 1000);
        check(pace.play(new short[2], 2, 14401)); // shorter than the fade

        // The player starts 2 s late. Afterwards the delay stays short for good.
        pace = new BluetoothPace(48000);
        long written = 0, head = 0;
        for (int ms = 0; ms < 10000; ms += 10) {
            if (ms >= 2000) head = Math.min(written, head + 480);
            if (pace.play(new short[960], 960, (int) (written - head))) written += 480;
            check(written - head <= 24000); // never more than the player holds
            if (ms > 2500) check(written - head > 0 && written - head <= 14880);
        }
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
        Headset real = new Headset();
        BluetoothSinkTest headset = new BluetoothSinkTest(real);
        headset.headsetRecords();
        headset.headsetChannel(real);
        headset.stream();
        connectsToGuest();
        pace();
        BluetoothSinkTest accessory = new BluetoothSinkTest(true);
        accessory.accessoryDiscovery();
        accessory.accessoryStream();
        accessory.stream();
        BluetoothSinkTest serial = new BluetoothSinkTest(true, false);
        serial.serialOnly();
        serial.accessoryStream();
        new BluetoothSinkTest(true, false).initiate();
        new BluetoothSinkTest(true, false).restartCarPlay();
        new BluetoothSinkTest(true, false).carPlayDisconnectRace();
        new BluetoothSinkTest(true, false).responderDisconnectRace();
        System.out.println("BluetoothSinkTest: ok");
    }

    private static int le(byte[] b, int o) {
        return (b[o] & 255) | (b[o + 1] & 255) << 8;
    }

    private void restartCarPlay() throws IOException {
        // 1. When RFCOMM is open, restartCarPlayClient() disconnects RFCOMM (0x43) first,
        // tolerates in-flight RFCOMM frames (e.g. guest UA for DISC) during teardown without
        // aborting the ACL, then restarts SDP client discovery (0x44) on code 7.
        open(0x43, 3);
        sink.restartCarPlayClient();
        byte[] discReq = reply(1);
        check(discReq.length == 8 && discReq[0] == 6 && le(discReq, 6) == 0x43);
        // Delayed RFCOMM UA / UIH frame arriving while RFCOMM is closing must be ignored safely.
        send(0x43, 9, 0x73, 1, 0xf3);
        check(replies.isEmpty());
        int reqId = discReq[1] & 255;
        int remoteCid = le(discReq, 4);
        send(1, 7, reqId, 4, 0, remoteCid & 255, remoteCid >> 8, 0x43, 0);
        byte[] sdpConn = reply(1);
        check(sdpConn.length == 8 && sdpConn[0] == 2 && le(sdpConn, 4) == 1 && le(sdpConn, 6) == 0x44);
        check(replies.isEmpty());

        // 2. When neither RFCOMM nor SDP client is open, restartCarPlayClient() starts SDP directly.
        BluetoothSinkTest idle = new BluetoothSinkTest(true, false);
        idle.sink.restartCarPlayClient();
        byte[] directSdp = idle.reply(1);
        check(directSdp.length == 8 && directSdp[0] == 2 && le(directSdp, 4) == 1 && le(directSdp, 6) == 0x44);
        check(idle.replies.isEmpty());

        // 3. Crossed L2CAP Disconnection Requests (code 6 from both sides): late code 7 for our
        // request must be idempotent and never abort the restarted SDP discovery.
        BluetoothSinkTest crossed = new BluetoothSinkTest(true, false);
        crossed.open(0x43, 3);
        crossed.sink.restartCarPlayClient();
        byte[] ourDisc = crossed.reply(1);
        check(ourDisc.length == 8 && ourDisc[0] == 6 && le(ourDisc, 6) == 0x43);
        int ourId = ourDisc[1] & 255;
        int remCid = le(ourDisc, 4);
        // Guest simultaneously sends code 6 for the same channel.
        crossed.send(1, 6, 77, 4, 0, 0x43, 0, remCid & 255, remCid >> 8);
        crossed.expect(1, 7, 77, 4, 0, 0x43, 0, remCid & 255, remCid >> 8);
        byte[] restartedSdp = crossed.reply(1);
        check(restartedSdp.length == 8 && restartedSdp[0] == 2 && le(restartedSdp, 6) == 0x44);
        // Guest's code 7 reply to our earlier code 6 arrives late and must be ignored cleanly.
        crossed.send(1, 7, ourId, 4, 0, remCid & 255, remCid >> 8, 0x43, 0);
        check(crossed.replies.isEmpty());

        // 4. Overlapping SDP client + open RFCOMM: restartCarPlayClient() tears down SDP first,
        // tolerates an outstanding SDP reply arriving before code 7, refuses any guest DLCI open
        // on the retiring RFCOMM channel while SDP closes, then automatically tears down RFCOMM
        // on SDP's code 7, and restarts SDP on RFCOMM's code 7.
        BluetoothSinkTest overlap2 = new BluetoothSinkTest(true, false);
        overlap2.sink.startCarPlayClient();
        byte[] sdpOpen = overlap2.reply(1);
        int sdpId = sdpOpen[1] & 255;
        overlap2.accept(sdpId, 0x44, 0x80);
        overlap2.reply(0x180); // initial SDP query
        // Guest opens RFCOMM control channel while SDP_CLIENT is still connected.
        overlap2.open(0x43, 3);
        overlap2.send(0x43, 3, 0x3f, 1, 0x1c);
        overlap2.expect(324, 3, 0x73, 1, 0xd7);
        // Now trigger restart while BOTH SDP_CLIENT and RFCOMM are open.
        overlap2.sink.restartCarPlayClient();
        byte[] sdpDisc = overlap2.reply(1);
        check(sdpDisc.length == 8 && sdpDisc[0] == 6 && le(sdpDisc, 6) == 0x44);
        // Outstanding valid SDP response arrives between code 6 and code 7: must be discarded cleanly.
        overlap2.send(0x44, 7, 0, 1, 0, 10, 0, 7, 0x35, 5, 0x35, 3, 0x09, 0, 4, 0);
        check(overlap2.replies.isEmpty());
        // Guest tries to open DLCI 2 on the retiring RFCOMM channel while SDP is still closing:
        // must be refused with DM without calling the accessory factory (opens stays 0).
        overlap2.send(0x43, 3, 0xef, 21, 0x83, 17, 2, 0xf0, 7, 0, 0, 2, 0, 0, 0x70);
        overlap2.expect(324, 1, 0xef, 21, 0x81, 17, 2, 0xe0, 7, 0, 200, 0, 0, 7, 0xaa);
        overlap2.send(0x43, 11, 0x3f, 1, 0x59);
        overlap2.expect(324, 11, 0x1f, 1, 0x73);
        check(overlap2.opens == 0 && overlap2.closes == 0);
        // Complete SDP_CLIENT disconnect -> must immediately send RFCOMM disconnect (no stall).
        overlap2.send(1, 7, sdpDisc[1] & 255, 4, 0, le(sdpDisc, 4) & 255, le(sdpDisc, 4) >> 8, 0x44, 0);
        byte[] rfDisc = overlap2.reply(1);
        check(rfDisc.length == 8 && rfDisc[0] == 6 && le(rfDisc, 6) == 0x43);
        // Complete RFCOMM disconnect -> must now start fresh SDP discovery, and reopen succeeds after.
        overlap2.send(1, 7, rfDisc[1] & 255, 4, 0, le(rfDisc, 4) & 255, le(rfDisc, 4) >> 8, 0x43, 0);
        byte[] freshSdp = overlap2.reply(1);
        check(freshSdp.length == 8 && freshSdp[0] == 2 && le(freshSdp, 4) == 1 && le(freshSdp, 6) == 0x44);
        check(overlap2.replies.isEmpty());

        // 5. Pending SDP connection survives guest RFCOMM open + disconnect before the final
        // SDP Connection Response arrives: client must remain non-null while SDP_CLIENT.pending
        // is nonzero so the response is accepted and rediscovery proceeds to RFCOMM open.
        BluetoothSinkTest pendingSdp = new BluetoothSinkTest(true, false);
        pendingSdp.sink.startCarPlayClient();
        byte[] pendOpen = pendingSdp.reply(1);
        check(pendOpen.length == 8 && pendOpen[0] == 2 && le(pendOpen, 4) == 1 && le(pendOpen, 6) == 0x44);
        int pendId = pendOpen[1] & 255;
        // Guest replies Pending (result=1), leaving SDP_CLIENT.pending nonzero with remote=0, closing=0.
        pendingSdp.send(1, 3, pendId, 8, 0, 0, 0, 0x44, 0, 1, 0, 0, 0);
        check(pendingSdp.replies.isEmpty());
        // Before final SDP Connection Response arrives, guest opens and disconnects its own RFCOMM channel.
        pendingSdp.open(0x43, 3);
        pendingSdp.send(1, 6, 88, 4, 0, 0x43, 0, 68, 1);
        pendingSdp.expect(1, 7, 88, 4, 0, 0x43, 0, 68, 1);
        check(pendingSdp.replies.isEmpty());
        // Now deliver the final SDP Connection Response (Success): must be accepted, configure SDP,
        // emit the SDP query, and upon receiving the CarPlay record open RFCOMM to the guest.
        pendingSdp.send(1, 3, pendId, 8, 0, 128, 1, 0x44, 0, 0, 0, 0, 0);
        byte[] pendCfg = pendingSdp.reply(1);
        check(Arrays.equals(pendCfg, bytes(4, pendCfg[1], 8, 0, 128, 1, 0, 0, 1, 2, 0xe8, 3)));
        pendingSdp.send(1, 5, pendCfg[1], 6, 0, 0x44, 0, 0, 0, 0, 0);
        pendingSdp.send(1, 4, 21, 8, 0, 0x44, 0, 0, 0, 1, 2, 0, 3);
        pendingSdp.expect(1, 5, 21, 6, 0, 128, 1, 0, 0, 0, 0);
        byte[] pendQuery = pendingSdp.reply(384);
        check(pendQuery.length == 35 && pendQuery[0] == 6 && pendQuery[2] == 1 && pendQuery[23] == (byte) 0xfe);
        byte[] record = bytes(0x36, 0, 41, 0x35, 39,
                9, 0, 1, 0x35, 17, 0x1c, 0, 0, 0, 0, 0xde, 0xca, 0xfa, 0xde, 0xde, 0xca, 0xde, 0xaf, 0xde, 0xca, 0xca, 0xfe,
                9, 0, 4, 0x35, 12, 0x35, 3, 0x19, 1, 0, 0x35, 5, 0x19, 0, 3, 8, 14);
        pendingSdp.sink.receive(packet(0x44, fragment(1, record, 0)));
        byte[] pendSdpDisc = pendingSdp.reply(1);
        check(pendSdpDisc.length == 8 && pendSdpDisc[0] == 6 && le(pendSdpDisc, 6) == 0x44);
        byte[] pendRfOpen = pendingSdp.reply(1);
        check(pendRfOpen.length == 8 && pendRfOpen[0] == 2 && le(pendRfOpen, 4) == 3 && le(pendRfOpen, 6) == 0x43);
        check(pendingSdp.replies.isEmpty());
    }

    private void carPlayDisconnectRace() throws IOException {
        sink.startCarPlayClient();
        expect(1, 2,1,4,0, 1,0,68,0);
        accept(1, 68, 128);
        reply(384); // SDP query
        byte[] record = bytes(0x36,0,41, 0x35,39,
                9,0,1,0x35,17,0x1c, 0,0,0,0,0xde,0xca,0xfa,0xde,0xde,0xca,0xde,0xaf,0xde,0xca,0xca,0xfe,
                9,0,4,0x35,12, 0x35,3,0x19,1,0, 0x35,5,0x19,0,3,8,14);
        sink.receive(packet(68, fragment(1, record, 0)));
        expect(1, 6,3,4,0, 128,1,68,0);
        expect(1, 2,4,4,0, 3,0,67,0);
        send(1, 7,3,4,0, 128,1,68,0);
        accept(4, 67, 129);
        expect(385, 3,0x3f,1,0x1c);
        send(67, 3,0x73,1,0xd7);
        expect(385, 3,0xef,21, 0x83,17,28,0xf0,7,0,200,0,0,7, 0x70);
        send(67, 1,0xef,21, 0x81,17,28,0xe0,7,0,200,0,0,0, 0xaa);
        expect(385, 0x73,0x3f,1,0x28);
        send(67, 0x73,0x73,1,0xe3);
        expect(385, 3,0xef,9, 0xe3,5,0x73,0x8d, 0x70);
        // RFCOMM 1.2 allows a 5-byte MSC carrying the optional break signal octet.
        send(67, 1,0xef,11, 0xe3,7,0x73,0x8d,0x01, 0xaa);
        expect(385, 3,0xef,11, 0xe1,7,0x73,0x8d,0x01, 0x70);
        // Peer drops RFCOMM -> we emit DISC(28).
        toGuest.disconnected();
        expect(385, 0x73,0x53,1,0xc9);
        check(closes == 1);
        // In-flight MSC command (4- and 5-byte), late MSC response, and delayed UA frames
        // arriving during teardown must be absorbed cleanly without throwing IOException.
        send(67, 1,0xef,9, 0xe3,5,0x73,0x8d, 0xaa);
        expect(385, 3,0xef,9, 0xe1,5,0x73,0x8d, 0x70);
        send(67, 1,0xef,11, 0xe3,7,0x73,0x8d,0x01, 0xaa);
        expect(385, 3,0xef,11, 0xe1,7,0x73,0x8d,0x01, 0x70);
        send(67, 1,0xef,9, 0xe1,5,0x73,0x8d, 0xaa);
        send(67, 3,0x73,1,0xd7);
        send(67, 0x73,0x73,1,0xe3);
        send(67, 1,0x53,1,0x9c);
        expect(385, 1,0x73,1,0xb6);
        check(replies.isEmpty());
    }

    private void responderDisconnectRace() throws IOException {
        // Guest initiates RFCOMM (responder role, client == null) and opens DLCI 2.
        // If the remote accessory drops immediately before MSC completes, we send
        // DISC(2) while the guest's 4- or 5-byte MSC command/reply is already in flight.
        open(67, 3);
        send(67, 3,0x3f,1,0x1c);
        expect(324, 3,0x73,1,0xd7);
        // Before any port opens, an unsolicited MSC must still be rejected.
        rejects(packet(67, bytes(3,0xef,9, 0xe3,5,11,0x8d, 0x70)));
        openPort();
        check(opens == 1);
        toGuest.disconnected();
        expect(324, 9,0x53,1,0xd9);
        check(closes == 1);
        // In-flight 4-byte and 5-byte MSC commands and late MSC reply arriving during
        // responder-side DISC(2) teardown must be absorbed cleanly without aborting ACL.
        send(67, 3,0xef,9, 0xe3,5,11,0x8d, 0x70);
        expect(324, 1,0xef,9, 0xe1,5,11,0x8d, 0xaa);
        send(67, 3,0xef,11, 0xe3,7,11,0x8d,0x01, 0x70);
        expect(324, 1,0xef,11, 0xe1,7,11,0x8d,0x01, 0xaa);
        send(67, 3,0xef,9, 0xe1,5,11,0x8d, 0x70);
        // Delayed UA(2) finishes teardown and clears closingPort.
        send(67, 9,0x73,1,0xf3);
        check(replies.isEmpty());
        // After UA(2) completes teardown, unsolicited MSC is rejected again.
        rejects(packet(67, bytes(3,0xef,9, 0xe3,5,11,0x8d, 0x70)));
        // A fresh PN + SABM(2) on the same L2CAP channel succeeds cleanly.
        openPort();
        check(opens == 2);
        exchangeStatus();
        send(67, 3,0xef,9, 0xe1,5,11,0x8d, 0x70);
        send(67, 11,0x53,1,0xb8);
        expect(324, 11,0x73,1,0x92);
        check(closes == 2 && replies.isEmpty());
    }
}
