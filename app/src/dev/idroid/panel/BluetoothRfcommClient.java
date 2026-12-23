// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.Arrays;

/**
 * Head-unit side of Wireless iAP discovery. Bluetooth Core Vol 3 B, SDP
 * ServiceSearchAttribute transaction for the device UUID used by 24B156.
 * Request the two attributes needed to identify the service and its channel.
 */
final class BluetoothRfcommClient {
    private static final byte[] DEVICE_UUID = {0,0,0,0, (byte) 0xde,(byte) 0xca,(byte) 0xfa,(byte) 0xde,
            (byte) 0xde,(byte) 0xca,(byte) 0xde,(byte) 0xaf,(byte) 0xde,(byte) 0xca,(byte) 0xca,(byte) 0xfe};
    private static final int CHUNK = 192, LIMIT = 4096;
    private final ByteArrayOutputStream list = new ByteArrayOutputStream();
    private int transaction;
    private byte[] continuation = new byte[0];

    private static void require(boolean valid) throws IOException {
        if (!valid) throw new IOException("Invalid Wireless iAP service response");
    }

    byte[] query() throws IOException {
        require(transaction < 64);
        ByteBuffer b = ByteBuffer.allocate(35 + continuation.length);
        b.put((byte) 6).putShort((short) ++transaction).putShort((short) (b.capacity() - 5));
        b.put(new byte[]{0x35,17,0x1c}).put(DEVICE_UUID).putShort((short) CHUNK);
        b.put(new byte[]{0x35,6,9,0,1,9,0,4});
        b.put((byte) continuation.length).put(continuation);
        return b.array();
    }

    // Zero asks for another fragment, -1 means no suitable record.
    int response(byte[] data) throws IOException {
        ByteBuffer b = ByteBuffer.wrap(data);
        require(b.remaining() >= 5);
        int op = b.get() & 255;
        require(transaction != 0 && (b.getShort() & 65535) == transaction && (b.getShort() & 65535) == b.remaining());
        if (op == 1) return -1;
        require(op == 7 && b.remaining() >= 3);
        int count = b.getShort() & 65535;
        require(count > 0 && count <= CHUNK && count < b.remaining() && list.size() + count <= LIMIT);
        list.write(data, b.position(), count);
        b.position(b.position() + count);
        int length = b.get() & 255;
        require(length <= 16 && length == b.remaining());
        if (length != 0) {
            require(list.size() < LIMIT);
            byte[] next = new byte[length];
            b.get(next);
            require(!Arrays.equals(next, continuation));
            continuation = next;
            return 0;
        }
        ByteBuffer all = ByteBuffer.wrap(list.toByteArray());
        ByteBuffer records = sequence(all);
        require(!all.hasRemaining());
        int result = -1;
        while (records.hasRemaining()) {
            ByteBuffer attributes = sequence(records);
            boolean device = false;
            int channel = -1;
            while (attributes.hasRemaining()) {
                require(attributes.remaining() >= 3 && attributes.get() == 9);
                int id = attributes.getShort() & 65535;
                if (id == 1) {
                    ByteBuffer classes = sequence(attributes);
                    require(!device && classes.remaining() == 17 && classes.get() == 0x1c);
                    byte[] uuid = new byte[16];
                    classes.get(uuid);
                    require(Arrays.equals(uuid, DEVICE_UUID));
                    device = true;
                } else if (id == 4) {
                    require(channel < 0);
                    ByteBuffer protocols = sequence(attributes);
                    ByteBuffer l2cap = sequence(protocols);
                    require(uuid16(l2cap) == 0x0100);
                    if (l2cap.hasRemaining())
                        require(l2cap.remaining() == 3 && l2cap.get() == 9 && l2cap.getShort() == 3);
                    ByteBuffer serial = sequence(protocols);
                    require(uuid16(serial) == 3 && serial.remaining() == 2 && serial.get() == 8);
                    channel = serial.get() & 255;
                    require(channel >= 1 && channel <= 30 && !protocols.hasRemaining());
                } else {
                    throw new IOException("Unexpected SDP attribute");
                }
            }
            if (device && channel > 0 && result < 0) result = channel;
        }
        return result;
    }

    private static int uuid16(ByteBuffer b) throws IOException {
        require(b.remaining() >= 3 && b.get() == 0x19);
        return b.getShort() & 65535;
    }

    private static ByteBuffer sequence(ByteBuffer b) throws IOException {
        require(b.remaining() >= 2);
        int tag = b.get() & 255;
        require(tag == 0x35 || (tag == 0x36 && b.remaining() >= 2));
        int size = tag == 0x35 ? b.get() & 255 : b.getShort() & 65535;
        require(size <= b.remaining());
        ByteBuffer result = b.slice();
        result.limit(size);
        b.position(b.position() + size);
        return result;
    }
}
