// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import java.nio.ByteBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

/**
 * Read only the Wi-Fi configuration and start-session announcements from
 * a selected CarPlay accessory. Packet and parameter layouts based on the
 * 24B156 session and xcertplay 1.2.1, Iap2Messages.kt. The original bytes
 * go to the guest unchanged. No connection state survives the RFCOMM port.
 */
final class BluetoothHandoff {
    interface Target {
        void handoff(String ssid, String passphrase, String host, int port);
    }

    private final Target target;
    private final byte[] header = new byte[9];
    private final byte[] message = new byte[2048];
    private int used, remaining, checksum;

    BluetoothHandoff(Target target) {
        this.target = target;
    }

    private static int u16(byte[] b, int pos) {
        return (b[pos] & 255) << 8 | (b[pos + 1] & 255);
    }

    // RFCOMM reads can split or combine link packets. Never search arbitrary
    // payloads for a control message or follow a length outside its packet.
    void accept(byte[] bytes) {
        for (byte b : bytes) {
            if (remaining == 0) {
                if (used == 0 && b != (byte) 0xff) continue;
                if (used == 1 && b != 0x5a) {
                    used = b == (byte) 0xff ? 1 : 0;
                    continue;
                }
                header[used++] = b;
                if (used != header.length) continue;
                used = 0;
                int sum = 0;
                for (byte value : header) sum += value;
                int length = u16(header, 2);
                if ((sum & 255) != 0 || length <= header.length) continue;
                remaining = length - header.length;
                checksum = 0;
                continue;
            }
            checksum += b;
            if (--remaining != 0) {
                // Buffer only the message header until its type is known.
                if (used < message.length && (used < 6 || wifiType(u16(message, 4)))) message[used] = b;
                ++used;
                continue;
            }
            if ((checksum & 255) == 0 && used >= 6 && used <= message.length
                    && u16(message, 0) == 0x4040 && u16(message, 2) == used && wifiType(u16(message, 4)))
                control(u16(message, 4), used);
            Arrays.fill(message, 0, Math.min(used, message.length), (byte) 0);
            used = 0;
        }
    }

    private static boolean wifiType(int id) {
        return id == 0x5703 || id == 0x4301;
    }

    private String text(int start, int end, int maxBytes) {
        if (start >= end || message[end - 1] != 0 || end - start - 1 > maxBytes) return null;
        for (int i = start; i < end - 1; ++i) if (message[i] == 0) return null;
        try {
            return StandardCharsets.UTF_8.newDecoder().decode(ByteBuffer.wrap(message, start, end - start - 1)).toString();
        } catch (CharacterCodingException malformed) {
            return null;
        }
    }

    private void control(int id, int end) {
        int start = 6, port = 0;
        boolean session = id == 0x4301;
        if (session) {
            int group = 0, groupEnd = 0;
            for (int p = start; p < end; ) {
                if (end - p < 4) return;
                int size = u16(message, p), type = u16(message, p + 2);
                if (size < 4 || p + size > end) return;
                if (type == 1) {
                    if (group != 0) return;
                    group = p + 4;
                    groupEnd = p + size;
                } else if (type == 2) {
                    if (port != 0 || size != 8 || u16(message, p + 4) != 0) return;
                    port = u16(message, p + 6);
                    if (port == 0) return;
                }
                p += size;
            }
            if (group == 0) return;
            start = group;
            end = groupEnd;
        }
        String ssid = null, passphrase = null, host = null;
        int security = -1;
        for (int p = start; p < end; ) {
            if (end - p < 4) return;
            int size = u16(message, p), type = u16(message, p + 2);
            if (size < 4 || p + size > end) return;
            if (type == (session ? 0 : 1)) {
                if (ssid != null || (ssid = text(p + 4, p + size, 32)) == null) return;
            } else if (type == (session ? 1 : 2)) {
                if (passphrase != null || (passphrase = text(p + 4, p + size, 63)) == null) return;
            } else if (session && type == 3 && host == null) {
                String address = text(p + 4, p + size, 64);
                if (CarPlayRoute.ipv4(address) != null) host = address;
            } else if (type == (session ? 4 : 3)) {
                if (security != -1 || size != 5) return;
                security = message[p + 4] & 255;
            }
            p += size;
        }
        if (security != 2 || ssid == null || ssid.isEmpty() || passphrase == null || passphrase.length() < 8) return;
        target.handoff(ssid, passphrase, port == 0 ? null : host, host == null ? 0 : port);
    }
}
