// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.panel;

import java.io.DataInputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/** Join the two sides of a PCM backlog drop without a hard step in the waveform. */
final class AudioCatchUp {
    private final int sample, frame;
    private final ByteBuffer start, end;

    AudioCatchUp(int rate, int channels, int bits, byte[] buffer) {
        sample = bits / 8;
        frame = channels * sample;
        // Two milliseconds of the old stream, allocated once per connection.
        start = ByteBuffer.allocate(rate / 500 * frame).order(ByteOrder.LITTLE_ENDIAN);
        end = ByteBuffer.wrap(buffer).order(ByteOrder.LITTLE_ENDIAN);
    }

    /** Called at a frame boundary. Read only already queued frames, returning bytes to play. */
    int readJoin(DataInputStream in, int available, long excess) throws IOException {
        int frames = available / frame;
        // Leave room for the incoming side even when the track alone exceeds the
        // keep target. Never wait for the next guest IO cycle to finish a join.
        int overlap = Math.min(start.capacity() / frame, frames / 2);
        int skip = (int) Math.min(excess / frame, frames - overlap);
        overlap = Math.min(overlap, skip);
        int bytes = overlap * frame;
        in.readFully(start.array(), 0, bytes);
        for (int left = skip * frame - bytes; left > 0;) {
            int drop = Math.min(left, end.capacity());
            in.readFully(end.array(), 0, drop);
            left -= drop;
        }
        in.readFully(end.array(), 0, bytes);
        return bytes;
    }

    /** If the playback head caught up while we read, the preceding samples are silence. */
    void blend(int bytes, boolean fromSilence) {
        int overlap = bytes / frame;
        for (int i = 0; i < overlap; i++) {
            float weight = (i + 1f) / (overlap + 1);
            for (int offset = i * frame; offset < (i + 1) * frame; offset += sample) {
                if (sample == 4) {
                    float a = fromSilence ? 0 : start.getFloat(offset), b = end.getFloat(offset);
                    end.putFloat(offset, a * (1 - weight) + b * weight);
                } else {
                    int a = fromSilence ? 0 : start.getShort(offset), b = end.getShort(offset);
                    end.putShort(offset, (short) Math.round(a + (b - a) * weight));
                }
            }
        }
    }
}
