// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.panel;

/** Numeric IPv4 only. Never resolve an accessory-supplied name on the default network. */
final class CarPlayRoute {
    private CarPlayRoute() { }

    static byte[] ipv4(String text) {
        if (text == null || text.length() > 15) return null;
        String[] parts = text.split("\\.", -1);
        if (parts.length != 4) return null;
        byte[] address = new byte[4];
        for (int i = 0; i < 4; ++i) {
            String part = parts[i];
            if (part.isEmpty() || part.length() > 3 || (part.length() > 1 && part.charAt(0) == '0'))
                return null;
            int value = 0;
            for (int j = 0; j < part.length(); ++j) {
                int digit = part.charAt(j) - '0';
                if (digit < 0 || digit > 9) return null;
                value = value * 10 + digit;
            }
            if (value > 255) return null;
            address[i] = (byte) value;
        }
        return unicast(address) ? address : null;
    }

    private static boolean unicast(byte[] ip) {
        if (ip == null || ip.length != 4) return false;
        int first = ip[0] & 255;
        return first != 0 && first != 127 && first < 224;
    }

    private static int number(byte[] a) {
        return a[0] << 24 | (a[1] & 255) << 16 | (a[2] & 255) << 8 | (a[3] & 255);
    }

    static boolean onLink(byte[] address, int prefix, byte[] peer) {
        if (prefix < 1 || prefix > 31 || !unicast(address) || !unicast(peer)) return false;
        int local = number(address), remote = number(peer), hosts = -1 >>> prefix;
        if (local == remote || ((local ^ remote) & ~hosts) != 0) return false;
        return prefix == 31 || ((local & hosts) != 0 && (local & hosts) != hosts
                && (remote & hosts) != 0 && (remote & hosts) != hosts);
    }
}
