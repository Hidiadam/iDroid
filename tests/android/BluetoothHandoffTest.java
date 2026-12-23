// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

public final class BluetoothHandoffTest {
    private static void check(boolean ok) {
        if (!ok) throw new AssertionError();
    }

    private static byte[] join(byte[]... parts) {
        int n = 0;
        for (byte[] part : parts) n += part.length;
        ByteBuffer b = ByteBuffer.allocate(n);
        for (byte[] part : parts) b.put(part);
        return b.array();
    }

    private static byte[] param(int id, byte[] value) {
        int n = 4 + value.length;
        return ByteBuffer.allocate(n).putShort((short) n).putShort((short) id).put(value).array();
    }

    private static byte[] text(String value) {
        return (value + "\0").getBytes(StandardCharsets.UTF_8);
    }

    private static byte[] message(int id, byte[] body) {
        int n = body.length + 6;
        return ByteBuffer.allocate(n).putShort((short) 0x4040).putShort((short) n).putShort((short) id)
                .put(body).array();
    }

    private static byte checksum(byte[] bytes) {
        byte sum = 0;
        for (byte b : bytes) sum -= b;
        return sum;
    }

    private static byte[] packet(byte[] payload) {
        byte[] header = ByteBuffer.allocate(8).putShort((short) 0xff5a).putShort((short) (payload.length + 10))
                .putInt(0x40010001).array();
        return join(header, new byte[]{checksum(header)}, payload, new byte[]{checksum(payload)});
    }

    private static void routeBoundaries() {
        for (String invalid : new String[]{null, "", "radio.invalid", "2001:db8::1", "::ffff:192.0.2.1",
                "192.0.2", "192..2.1", "192.0.2.", "192.0.2.1.", "192.0.2.1:80", " 192.0.2.1",
                "192.0.2.1\n", "192.0.002.1", "192.0.2.+1", "192.0.2.-1", "192.0.2.\u0661",
                "192.0.2.256", "0.1.2.3", "127.0.0.2", "224.0.0.1", "240.0.0.1", "255.255.255.255"})
            if (CarPlayRoute.ipv4(invalid) != null) throw new AssertionError("accepted " + invalid);
        check(Arrays.equals(CarPlayRoute.ipv4("223.255.255.254"), new byte[]{(byte) 223, -1, -1, -2}));
        byte[] local = CarPlayRoute.ipv4("192.0.2.129"), peer = CarPlayRoute.ipv4("192.0.2.130");
        for (int prefix : new int[]{-1, 0, 32, 33})
            check(!CarPlayRoute.onLink(local, prefix, peer));
        for (byte[] invalid : new byte[][]{null, new byte[3], new byte[16], {(byte) 224, 0, 0, 1}}) {
            check(!CarPlayRoute.onLink(invalid, 1, peer));
            check(!CarPlayRoute.onLink(local, 1, invalid));
        }
        check(CarPlayRoute.onLink(local, 1, peer));
        check(!CarPlayRoute.onLink(local, 24, local.clone()));
        check(CarPlayRoute.onLink(local, 30, peer));
        for (String excluded : new String[]{"192.0.2.128", "192.0.2.131", "192.0.2.133"}) {
            byte[] address = CarPlayRoute.ipv4(excluded);
            check(!CarPlayRoute.onLink(local, 30, address));
            check(!CarPlayRoute.onLink(address, 30, local));
        }
        // Both point-to-point endpoints are usable. The previous peer is
        // now in the next pair and must not survive the prefix change.
        byte[] other = CarPlayRoute.ipv4("192.0.2.128");
        check(CarPlayRoute.onLink(local, 31, other) && CarPlayRoute.onLink(other, 31, local));
        check(!CarPlayRoute.onLink(local, 31, peer));
        check(CarPlayRoute.onLink(CarPlayRoute.ipv4("192.0.2.255"), 23, CarPlayRoute.ipv4("192.0.3.0")));
    }

    private static byte[] session(String host, int port) {
        byte[] address = host == null ? new byte[0] : param(3, text(host));
        byte[] endpoint = port < 0 ? new byte[0] : param(2, ByteBuffer.allocate(4).putInt(port).array());
        byte[] group = param(1, join(param(0, text("Synthetic radio")), param(1, text("test-only")),
                address, param(4, new byte[]{2})));
        return packet(message(0x4301, join(group, endpoint)));
    }

    private static void sessionBoundaries() {
        List<String> endpoints = new ArrayList<>();
        BluetoothHandoff.Target target = (ssid, password, host, port) -> {
            if (host == null || port == 0) check(host == null && port == 0);
            else endpoints.add(host + ":" + port);
        };
        BluetoothHandoff first = new BluetoothHandoff(target);
        first.accept(session("192.0.2.10", 1));
        // Never assemble a usable endpoint from separate announcements.
        first.accept(session("192.0.2.11", -1));
        first.accept(session(null, 443));
        first.accept(session("radio.invalid", 443));
        first.accept(session("127.0.0.1", 443));
        first.accept(session("192.0.2.11", 0));
        first.accept(session("192.0.2.11", 65536));
        check(endpoints.equals(Arrays.asList("192.0.2.10:1")));

        // A new RFCOMM port must not complete a packet started on the old one.
        byte[] next = session("198.51.100.17", 65535);
        first.accept(Arrays.copyOf(next, next.length - 1));
        BluetoothHandoff second = new BluetoothHandoff(target);
        second.accept(new byte[]{next[next.length - 1]});
        check(endpoints.size() == 1);
        second.accept(next);
        check(endpoints.equals(Arrays.asList("192.0.2.10:1", "198.51.100.17:65535")));
    }

    public static void main(String[] args) {
        routeBoundaries();
        sessionBoundaries();
        byte[] name = text("Test radio");
        byte[] synthetic = text("test-only");
        byte[] mode = {2};
        byte[] config = packet(message(0x5703, join(param(1, name), param(2, synthetic), param(3, mode))));
        byte[] endpoint = param(2, ByteBuffer.allocate(4).putInt(53217).array());
        byte[] group = param(1, join(param(0, name), param(1, synthetic), param(2, new byte[]{36}),
                param(3, text("2001:db8::1")), param(3, text("192.0.2.10")), param(4, mode)));
        byte[] start = packet(message(0x4301, join(endpoint, group)));
        byte[] stream = join(config, start), original = stream.clone();
        int[] calls = new int[1];
        BluetoothHandoff.Target target = (ssid, password, host, port) -> {
            check(Arrays.equals(text(ssid), name) && Arrays.equals(text(password), synthetic));
            if ((calls[0]++ & 1) == 0) check(host == null && port == 0);
            else check("192.0.2.10".equals(host) && port == 53217);
        };
        for (int i = 0; i <= stream.length; ++i) {
            BluetoothHandoff handoff = new BluetoothHandoff(target);
            handoff.accept(Arrays.copyOfRange(stream, 0, i));
            handoff.accept(Arrays.copyOfRange(stream, i, stream.length));
            check(calls[0] == 2 * (i + 1));
        }
        check(Arrays.equals(original, stream));
        BluetoothHandoff handoff = new BluetoothHandoff(target);
        int before = calls[0];
        handoff.accept(packet(message(0x1234, message(0x4301, join(endpoint, group)))));
        handoff.accept(packet(message(0x4301, join(endpoint, group, new byte[]{0,3,0,1}))));
        handoff.accept(packet(message(0x4301, join(endpoint, endpoint, group))));
        handoff.accept(packet(message(0x4301, join(param(2, new byte[]{1,0,0,1}), group))));
        handoff.accept(packet(message(0x5703, join(param(1, name), param(2, synthetic), param(3, new byte[]{0})))));
        handoff.accept(packet(message(0x5703, join(param(1, text("a\0b")), param(2, synthetic), param(3, mode)))));
        byte[] bad = start.clone();
        bad[bad.length - 1] ^= 1;
        handoff.accept(bad);
        handoff.accept(packet(message(0x4301, new byte[4096])));
        check(calls[0] == before);
        for (byte b : stream) handoff.accept(new byte[]{b});
        check(calls[0] == before + 2);
        System.out.println("BluetoothHandoffTest: ok");
    }
}
