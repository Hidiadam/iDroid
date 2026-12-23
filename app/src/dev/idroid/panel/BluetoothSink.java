// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import java.io.IOException;
import java.util.Arrays;

/**
 * One guest-facing A2DP sink with an optional iAP2 accessory. Basic
 * L2CAP and SDP (Core Vol 3 A/B), single-packet AVDTP and SBC (A2DP §4.3).
 * No HCI, service queries or compressed media are forwarded to the radio.
 */
final class BluetoothSink {
    interface Output {
        void send(byte[] pdu) throws IOException;
        void play(int rate, short[] samples, int count) throws IOException;
        void pause();
    }

    static final int MTU = 1000;
    private static final int SDP = 0x40, SIGNAL = 0x41, MEDIA = 0x42, RFCOMM = 0x43, SDP_CLIENT = 0x44;
    private static final int SEID = 1 << 2;
    private final Output output;
    private final Channel[] channels;
    private final BluetoothRfcomm rfcomm;
    private final boolean audio;
    private BluetoothRfcommClient client;
    private int serverChannel;
    private int identifier;
    private byte[] configuration;
    private boolean opened, streaming;
    private int rate;
    private BluetoothSbc decoder;
    private final short[] pcm = new short[15 * 256];

    BluetoothSink(Output output) { this(output, null); }

    BluetoothSink(Output output, BluetoothRfcomm.Factory accessory) {
        this(output, accessory, true);
    }

    BluetoothSink(Output output, BluetoothRfcomm.Factory accessory, boolean audio) {
        this.output = output;
        this.audio = audio;
        channels = new Channel[accessory == null ? 3 : audio ? 4 : 5];
        for (int i = 0; i < channels.length; ++i) channels[i] = new Channel(SDP + i);
        rfcomm = accessory == null ? null : new BluetoothRfcomm(accessory,
                frame -> send(channel(RFCOMM).remote, frame));
    }

    void close() {
        if (rfcomm != null) rfcomm.close();
    }

    // Called once on the selected head unit's serial-only ACL. Give iOS
    // first choice of role. Never run two multiplexers on the same link.
    void startCarPlayClient() throws IOException {
        if (rfcomm == null || audio || client != null || channel(RFCOMM).remote != 0) return;
        client = new BluetoothRfcommClient();
        connectToGuest(channel(SDP_CLIENT), 1);
    }

    private int nextId() {
        if (++identifier > 255) identifier = 1;
        return identifier;
    }

    private void connectToGuest(Channel ch, int psm) throws IOException {
        ch.pending = nextId();
        signal(2, ch.pending, bytes(psm,0,ch.local,0));
    }

    private void configuration(Channel ch, int remote) throws IOException {
        ch.remote = remote;
        ch.mtu = 672; // L2CAP default
        ch.pending = nextId();
        signal(4, ch.pending, bytes(remote, remote >> 8, 0,0,1,2,MTU,MTU >> 8));
    }

    private void responseFromGuest(int id, byte[] p) throws IOException {
        require(p.length == 8);
        Channel ch = channel(le(p, 2));
        require((ch.local == SDP_CLIENT || ch.local == RFCOMM) && ch.pending == id && ch.remote == 0);
        int result = le(p, 4);
        if (result == 1) return; // pending
        if (result != 0) {
            ch.pending = 0;
            if (ch.local == RFCOMM) serverChannel = 0;
            return;
        }
        int remote = le(p, 0);
        require(remote >= 0x40 && le(p, 6) == 0);
        for (Channel other : channels) require(remote != other.remote);
        configuration(ch, remote);
    }

    private void discoveryResponse(Channel ch, byte[] data) throws IOException {
        int found = client.response(data);
        if (found == 0) {
            send(ch.remote, client.query());
            return;
        }
        ch.closing = nextId();
        signal(6, ch.closing, bytes(ch.remote, ch.remote >> 8, ch.local, 0));
        Channel serial = channel(RFCOMM);
        if (found > 0 && serial.remote == 0 && serial.pending == 0) {
            serverChannel = found;
            connectToGuest(serial, 3);
        }
    }

    private static final class Channel {
        final int local;
        int remote, pending, mtu, closing;
        boolean configured;

        Channel(int local) { this.local = local; }

        boolean ready() { return remote != 0 && configured && pending == 0 && closing == 0; }
    }

    private static byte[] bytes(int... values) {
        byte[] result = new byte[values.length];
        for (int i = 0; i < values.length; ++i) result[i] = (byte) values[i];
        return result;
    }

    private static int le(byte[] b, int pos) { return (b[pos] & 255) | ((b[pos + 1] & 255) << 8); }
    private static int be(byte[] b, int pos) { return ((b[pos] & 255) << 8) | (b[pos + 1] & 255); }

    private static void require(boolean ok) throws IOException {
        if (!ok) throw new IOException("Invalid Bluetooth audio packet");
    }

    private static byte[] append(byte[] head, byte[] body) {
        byte[] result = Arrays.copyOf(head, head.length + body.length);
        System.arraycopy(body, 0, result, head.length, body.length);
        return result;
    }

    private void send(int cid, byte[] body) throws IOException {
        require(body.length <= 247);
        output.send(append(bytes(body.length, 0, cid, cid >> 8), body));
    }

    private void signal(int code, int id, byte[] params) throws IOException {
        send(1, append(bytes(code, id, params.length, 0), params));
    }

    private Channel channel(int local) throws IOException {
        require(local >= SDP && local - SDP < channels.length);
        return channels[local - SDP];
    }

    void receive(byte[] pdu) throws IOException {
        require(pdu.length >= 4 && pdu.length <= MTU + 4 && le(pdu, 0) == pdu.length - 4);
        int cid = le(pdu, 2);
        if (cid == 1) {
            int pos = 4;
            while (pos < pdu.length) {
                require(pos + 4 <= pdu.length);
                int end = pos + 4 + le(pdu, pos + 2);
                require(end <= pdu.length);
                command(pdu[pos] & 255, pdu[pos + 1] & 255, Arrays.copyOfRange(pdu, pos + 4, end));
                pos = end;
            }
            return;
        }
        Channel ch = channel(cid);
        require(ch.ready());
        if (cid == MEDIA) media(pdu);
        else {
            byte[] data = Arrays.copyOfRange(pdu, 4, pdu.length);
            if (cid == RFCOMM) rfcomm.receive(data, ch.mtu);
            else if (cid == SDP_CLIENT) discoveryResponse(ch, data);
            else send(ch.remote, cid == SDP ? service(data, ch.mtu) : avdtp(data));
        }
    }

    private void connect(int id, int psm, int remote) throws IOException {
        int result = 0;
        boolean serial = psm == 3 && rfcomm != null;
        Channel ch = channel(psm == 1 ? SDP : serial ? RFCOMM : opened ? MEDIA : SIGNAL);
        if (psm != 1 && !(audio && psm == 0x19) && !serial) result = 2; // PSM not supported
        else if (remote < 0x40) result = 6;
        else {
            if (ch.remote != 0 || ch.pending != 0) result = 4;
            for (Channel other : channels) if (other.remote == remote) result = 7;
        }
        signal(3, id, bytes(result == 0 ? ch.local : 0, 0, remote, remote >> 8, result, 0, 0, 0));
        if (result != 0) return;
        configuration(ch, remote);
    }

    private void command(int code, int id, byte[] p) throws IOException {
        require(id != 0);
        if (code == 10) { // Information Request. Basic mode only.
            require(p.length == 2);
            signal(11, id, le(p, 0) == 2 ? bytes(2,0,0,0,0,0,0,0) : bytes(p[0],p[1],1,0));
        } else if (code == 2) {
            require(p.length == 4);
            connect(id, le(p, 0), le(p, 2));
        } else if (client != null && code == 3) {
            responseFromGuest(id, p);
        } else if (client != null && code == 7) {
            Channel ch = channel(SDP_CLIENT);
            require(ch.closing == id && p.length == 4 && le(p, 0) == ch.remote && le(p, 2) == ch.local);
            ch.remote = ch.closing = 0;
            ch.configured = false;
        } else if (code == 4 || code == 5 || code == 6) {
            require(p.length >= 4);
            Channel ch = channel(le(p, 0));
            require(ch.remote != 0);
            boolean ready = ch.ready();
            if (code == 4) { // Configure Request
                require(le(p, 2) == 0);
                int mtu = ch.mtu;
                for (int i = 4; i < p.length; ) {
                    require(i + 2 <= p.length);
                    int size = p[i + 1] & 255;
                    require(i + 2 + size <= p.length);
                    if (p[i] == 1) {
                        require(size == 2 && le(p, i + 2) >= 96);
                        mtu = le(p, i + 2);
                    } else require(p[i] < 0 || (p[i] == 2 && size == 2));
                    i += 2 + size;
                }
                // PN may already have sized queued RFCOMM frames. Reject
                // a smaller MTU with the previously accepted value.
                if (ch.local == RFCOMM && ch.configured && mtu < ch.mtu) {
                    signal(5, id, bytes(ch.remote, ch.remote >> 8, 0,0,1,0, 1,2,ch.mtu,ch.mtu >> 8));
                    return;
                }
                ch.mtu = mtu;
                ch.configured = true;
                signal(5, id, bytes(ch.remote, ch.remote >> 8, 0,0,0,0));
            } else if (code == 5) {
                require(ch.pending == id && p.length >= 6 && le(p, 2) == 0 && le(p, 4) == 0);
                ch.pending = 0;
            } else {
                require(p.length == 4 && le(p, 2) == ch.remote);
                signal(7, id, p);
                if (ch.local == RFCOMM) {
                    rfcomm.close();
                    serverChannel = 0;
                } else if (ch.local != SDP && ch.local != SDP_CLIENT) reset();
                ch.remote = ch.pending = ch.closing = 0;
                ch.configured = false;
            }
            if (!ready && ch.ready()) {
                if (ch.local == SDP_CLIENT) send(ch.remote, client.query());
                if (ch.local == RFCOMM && serverChannel != 0) rfcomm.initiate(serverChannel, ch.mtu);
            }
        } else if (code == 8 && p.length <= 44) signal(9, id, p);
        else if (code != 1) signal(1, id, bytes(0, 0));
    }

    // Record 0x10001: Audio Sink, AVDTP over L2CAP, Public Browse Group,
    // A2DP profile descriptor, service name and headphone feature.
    private static final byte[] RECORD = bytes(
            9,0,0, 10,0,1,0,1,
            9,0,1, 0x35,3, 0x19,0x11,0x0b,
            9,0,4, 0x35,16, 0x35,6, 0x19,1,0, 9,0,0x19, 0x35,6, 0x19,0,0x19, 9,1,3,
            9,0,5, 0x35,3, 0x19,0x10,2,
            9,0,9, 0x35,8, 0x35,6, 0x19,0x11,0x0d, 9,1,3,
            9,1,0, 0x25,10, 'A','u','d','i','o',' ','S','i','n','k',
            9,3,0x11, 9,0,1);

    // SDP (Bluetooth Core Vol 3 B). The accessory UUID is the service class
    // observed in iOS 24B156's Wireless iAP search. The device role uses a
    // different UUID. Only advertise the accessory end of the connection.
    private static final byte[] ACCESSORY_UUID = bytes(
            0,0,0,0, 0xde,0xca,0xfa,0xde, 0xde,0xca,0xde,0xaf, 0xde,0xca,0xca,0xff);
    private static final byte[][] ACCESSORY = {
            bytes(9,0,0, 10,0,1,0,2),
            append(bytes(9,0,1, 0x35,17,0x1c), ACCESSORY_UUID),
            bytes(9,0,4, 0x35,12, 0x35,3,0x19,1,0, 0x35,5,0x19,0,3,8,1),
            bytes(9,0,5, 0x35,3,0x19,0x10,2),
            bytes(9,1,0, 0x25,12, 'W','i','r','e','l','e','s','s',' ','i','A','P')
    };

    // The guest may read just ProtocolDescriptorList instead of all
    // attributes. Match individual uint16 IDs and ordered uint32 ranges.
    private static byte[] accessoryAttributes(byte[] request, int start) {
        int end = request.length - 1;
        if (start + 2 >= end || request[start] != 0x35 || (request[start + 1] & 255) != end - start - 2
                || request[end] != 0) return null;
        byte[] record = bytes();
        int previous = -1;
        for (int i = start + 2; i < end; ) {
            int kind = request[i++];
            if ((kind != 9 && kind != 10) || end - i < (kind == 9 ? 2 : 4)) return null;
            int lo = be(request, i), hi = kind == 9 ? lo : be(request, i + 2);
            if (lo <= previous || hi < lo) return null;
            previous = hi;
            i += kind == 9 ? 2 : 4;
            for (byte[] attribute : ACCESSORY) {
                int id = be(attribute, 1);
                if (lo <= id && id <= hi) record = append(record, attribute);
            }
        }
        return sequence(record);
    }

    private static byte[] sequence(byte[] data) {
        return append(bytes(0x35, data.length), data);
    }

    private static byte[] response(byte[] p, int op, byte[] body) {
        return append(bytes(op, p[1], p[2], 0, body.length), body);
    }

    private static byte[] attributes(byte[] p, int op, byte[] list, int limit, int mtu) {
        // Only single-response transactions. Account for the SDP header, byte
        // count and empty continuation state in the peer's L2CAP receive MTU.
        if (list.length > limit || list.length + 8 > mtu) return response(p, 1, bytes(0,6));
        return response(p, op, append(bytes(0,list.length), append(list, bytes(0))));
    }

    private static boolean fullRange(byte[] p, int start) {
        return p.length == start + 8 && p[start] == 0x35 && p[start + 1] == 5 && p[start + 2] == 10
                && be(p, start + 3) == 0 && be(p, start + 5) == 0xffff && p[start + 7] == 0;
    }

    // 24B156 searches for a single UUID, then reads the full attribute
    // range. Also handle the combined search/attribute query for iAP2.
    private byte[] service(byte[] p, int mtu) throws IOException {
        require(p.length >= 5 && be(p, 3) == p.length - 5);
        if (p[0] == 4 && p.length >= 11) {
            if (be(p, 9) < 7 || (rfcomm == null && be(p, 9) < RECORD.length + 2))
                return response(p, 1, bytes(0,3));
            if (rfcomm != null && be(p, 5) == 1 && be(p, 7) == 2) {
                byte[] list = accessoryAttributes(p, 11);
                return list == null ? response(p, 1, bytes(0,3)) : attributes(p, 5, list, be(p, 9), mtu);
            }
            if (!fullRange(p, 11)) return response(p, 1, bytes(0,3));
            if (be(p, 5) == 1) {
                int handle = be(p, 7);
                if (handle == 1 && audio) return attributes(p, 5, sequence(RECORD), be(p, 9), mtu);
            }
            return response(p, 1, bytes(0,2)); // invalid handle
        }
        boolean search = p[0] == 2;
        if ((search || (rfcomm != null && p[0] == 6)) && p.length >= 13 && p[5] == 0x35) {
            int end = 7 + (p[6] & 255);
            boolean audio = false, accessory;
            if (end == 10 && p[7] == 0x19) {
                int uuid = be(p, 8);
                boolean both = uuid == 0x100 || uuid == 0x1002;
                audio = this.audio && (both || uuid == 0x110b || uuid == 0x110d || uuid == 0x19);
                accessory = rfcomm != null && (both || uuid == 3);
            } else if (rfcomm != null && end == 24 && p.length >= 27 && p[7] == 0x1c) {
                accessory = Arrays.equals(Arrays.copyOfRange(p, 8, end), ACCESSORY_UUID);
            } else return response(p, 1, bytes(0,3));
            int limit = be(p, end);
            if (search && limit != 0 && p.length == end + 3 && p[end + 2] == 0) {
                if (audio && accessory && limit >= 2)
                    return response(p, 3, bytes(0,2,0,2, 0,1,0,1, 0,1,0,2, 0));
                if (audio || accessory) return response(p, 3, bytes(0,1,0,1, 0,1,0,audio ? 1 : 2, 0));
                return response(p, 3, bytes(0,0,0,0,0));
            }
            if (!search && limit >= 7 && ((!audio && accessory) || fullRange(p, end + 2))) {
                byte[] records = audio ? sequence(RECORD) : bytes();
                if (accessory) {
                    byte[] list = accessoryAttributes(p, end + 2);
                    if (list == null) return response(p, 1, bytes(0,3));
                    records = append(records, list);
                }
                return attributes(p, 7, sequence(records), limit, mtu);
            }
        }
        return response(p, 1, bytes(0,3)); // unsupported request syntax
    }

    private void reset() {
        output.pause();
        configuration = null;
        decoder = null;
        streaming = opened = false;
    }

    private static final byte[] CAPABILITIES = bytes(1,0, 7,6,0,0, 0x33,0x15,2,53);

    private byte[] avdtp(byte[] p) throws IOException {
        require(p.length >= 2 && (p[0] & 15) == 0 && (p[1] & 0xc0) == 0);
        int op = p[1];
        byte[] accept = bytes(p[0] | 2, op);
        if (op == 1 && p.length == 2) // Discover a single audio sink.
            return append(accept, bytes(SEID | (configuration == null ? 0 : 2), 8));
        if (p.length < 3 || p[2] != SEID) return bytes(p[0] | 3, op, 0x12);
        if ((op == 2 || op == 12) && p.length == 3) return append(accept, CAPABILITIES);
        if (op == 3 && configuration == null) {
            // Set Configuration: media transport and one SBC codec.
            if (p.length != 14 || (p[3] & 3) != 0 || (p[3] & 255) < 4 || (p[3] & 255) >= 252
                    || p[4] != 1 || p[5] != 0 || p[6] != 7 || p[7] != 6 || p[8] != 0 || p[9] != 0
                    || (p[10] != 0x21 && p[10] != 0x22 && p[10] != 0x11 && p[10] != 0x12)
                    || p[11] != 0x15 || p[12] < 2 || p[13] < p[12] || p[13] > 53)
                return bytes(p[0] | 3, op, 7, 0x29);
            configuration = Arrays.copyOfRange(p, 4, p.length);
            rate = (p[10] & 0x20) != 0 ? 44100 : 48000;
        } else if (op == 4 && configuration != null && p.length == 3) {
            return append(accept, configuration);
        } else if (op == 6 && configuration != null && !opened && p.length == 3) {
            opened = true;
        } else if (op == 7 && opened && !streaming && channel(MEDIA).ready() && p.length == 3) {
            decoder = new BluetoothSbc(rate, (configuration[6] & 1) != 0, configuration[8], configuration[9]);
            streaming = true;
        } else if (op == 9 && streaming && p.length == 3) {
            streaming = false;
            output.pause();
        } else if ((op == 10 || (op == 8 && opened)) && p.length == 3) {
            reset();
        } else if (op == 7 || op == 9) {
            return bytes(p[0] | 3, op, SEID, 0x31);
        } else return bytes(p[0] | 3, op, 0x31);
        return accept;
    }

    private void media(byte[] p) throws IOException {
        // Four-byte L2CAP header, plain RTP v2 and a whole number of SBC frames.
        require(streaming && p.length >= 17 && (p[4] & 255) == 0x80 && p[16] > 0 && p[16] <= 15);
        int pos = 17, count = 0;
        for (int i = 0; i < p[16]; ++i) {
            pos = decoder.decode(p, pos, pcm, count);
            require(pos >= 0);
            count += 256;
        }
        require(pos == p.length);
        output.play(rate, pcm, count);
    }
}
