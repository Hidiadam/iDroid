// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.panel;

import java.io.ByteArrayInputStream;
import java.io.DataInputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

public final class AudioCatchUpTest {
    private static void check(boolean condition) {
        if (!condition) throw new AssertionError();
    }

    private static void test(int rate, int channels, int bits, boolean silent) throws Exception {
        int frame = channels * bits / 8;
        int fade = rate / 500, skip = rate / 10;
        byte[] buf = new byte[rate / 100 * frame];
        AudioCatchUp join = new AudioCatchUp(rate, channels, bits, buf);
        ByteBuffer data = ByteBuffer.allocate((skip + fade + 1) * frame).order(ByteOrder.LITTLE_ENDIAN);
        for (int i = 0; i < skip + fade; i++) {
            for (int ch = 0; ch < channels; ch++) {
                int sign = (i < skip ? -1 : 1) * (ch == 0 ? 1 : -1);
                if (bits == 32) data.putFloat(sign);
                else data.putShort((short) (sign * 32000));
            }
        }
        DataInputStream in = new DataInputStream(new ByteArrayInputStream(data.array()));
        int n = join.readJoin(in, in.available(), skip * frame);
        check(n == fade * frame && in.available() == frame);
        join.blend(n, silent);
        ByteBuffer out = ByteBuffer.wrap(buf).order(ByteOrder.LITTLE_ENDIAN);
        for (int i = 0; i < fade; i++) {
            for (int ch = 0; ch < channels; ch++) {
                double value = bits == 32 ? out.getFloat() : out.getShort() / 32000.0;
                double w = (i + 1.0) / (fade + 1);
                double expected = silent ? w : 2 * w - 1;
                check(Math.abs(value - (ch == 0 ? expected : -expected)) < .00002);
            }
        }
        // Even when all queued PCM is stale, a join must not wait for a new write
        // or consume any part of the following incomplete frame.
        for (int available = 0; available < 8 * frame; available++) {
            in = new DataInputStream(new ByteArrayInputStream(data.array(), 0, available));
            n = join.readJoin(in, available, Long.MAX_VALUE);
            check(n == available / frame / 2 * frame && in.available() == available % frame);
        }
    }

    public static void main(String[] args) throws Exception {
        for (int rate : new int[]{8000, 44100, 48000, 192000})
            for (int channels : new int[]{1, 2})
                for (int bits : new int[]{16, 32}) {
                    test(rate, channels, bits, false);
                    test(rate, channels, bits, true);
                }
        System.out.println("AudioCatchUpTest: ok");
    }
}
