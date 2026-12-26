// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

/**
 * Bounds the delay of the guest's Bluetooth audio. The guest sends in real
 * time, also while Android's own Bluetooth stream still starts or stalls.
 * What queued up meanwhile would otherwise stay as a delay for good.
 */
final class BluetoothPace {
    static final int BUFFER_MS = 500;
    private static final int MAX_MS = 300, KEEP_MS = 120, FADE_MS = 4;
    final int keep; // frames
    private final int max, fade;
    private boolean skipping;

    BluetoothPace(int rate) {
        keep = rate * KEEP_MS / 1000;
        max = rate * MAX_MS / 1000;
        fade = rate * FADE_MS / 1000;
    }

    /** False if these stereo samples have to be dropped. Fades at both ends of a gap. */
    boolean play(short[] samples, int count, int queuedFrames) {
        if (skipping) {
            if (queuedFrames > keep) return false;
            skipping = false;
            fade(samples, count, true);
        } else if (queuedFrames > max) {
            skipping = true;
            fade(samples, count, false);
        }
        return true;
    }

    private void fade(short[] samples, int count, boolean in) {
        int frames = Math.min(fade, count / 2), start = in ? 0 : count / 2 - frames;
        for (int i = 0; i < frames; ++i) {
            int gain = in ? i : frames - 1 - i;
            for (int j = 2 * (start + i); j < 2 * (start + i) + 2; ++j)
                samples[j] = (short) (samples[j] * gain / frames);
        }
    }
}
