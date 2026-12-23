// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.panel;

import android.view.KeyEvent;
import android.view.MotionEvent;

public final class TvRemoteTest {
    private static void check(int got, int want) {
        if (got != want) throw new AssertionError(got + " instead of " + want);
    }

    public static void main(String[] args) {
        TvRemote remote = new TvRemote(8);
        int[][] moves = {{80, 11, KeyEvent.KEYCODE_DPAD_RIGHT, 79},
                {-80, 0, KeyEvent.KEYCODE_DPAD_LEFT, 80},
                {-10, 40, KeyEvent.KEYCODE_DPAD_DOWN, 81},
                {0, -20, KeyEvent.KEYCODE_DPAD_UP, 82}};
        for (int[] move : moves) {
            check(remote.touch(MotionEvent.ACTION_DOWN, 0, 0, 0, 500), 0);
            check(remote.touch(MotionEvent.ACTION_UP, move[0], move[1], 100, 500), 0x70000 | move[3]);
            check(TvRemote.key(move[2]), 0x70000 | move[3]);
        }
        for (int cancel : new int[]{MotionEvent.ACTION_CANCEL, MotionEvent.ACTION_POINTER_DOWN}) {
            remote.touch(MotionEvent.ACTION_DOWN, 0, 0, 0, 500);
            remote.touch(cancel, 0, 0, 10, 500);
            check(remote.touch(MotionEvent.ACTION_UP, 0, 0, 50, 500), 0);
        }
        // A pinch can end in a long hold or a drag by the remaining finger.
        // Neither should send Home, Select or an arrow. The next swipe still works.
        for (int end : new int[]{0, 80}) {
            remote.touch(MotionEvent.ACTION_DOWN, 0, 0, 0, 500);
            check(remote.touch(MotionEvent.ACTION_POINTER_DOWN, 1, 1, 10, 500), 0);
            check(remote.touch(MotionEvent.ACTION_MOVE, 20, 20, 200, 500), 0);
            check(remote.touch(MotionEvent.ACTION_POINTER_UP, 20, 20, 300, 500), 0);
            check(remote.touch(MotionEvent.ACTION_UP, end, 0, 900, 500), 0);
            remote.touch(MotionEvent.ACTION_DOWN, 0, 0, 0, 500);
            check(remote.touch(MotionEvent.ACTION_UP, 80, 0, 100, 500), 0x7004f);
        }
        remote.touch(MotionEvent.ACTION_DOWN, 12, 12, 0, 500);
        check(remote.touch(MotionEvent.ACTION_UP, 20, 12, 499, 500), 0x70028);
        remote.touch(MotionEvent.ACTION_DOWN, 0, 0, 0, 500);
        check(remote.touch(MotionEvent.ACTION_UP, 0, 0, 500, 500), 0xc0060);
        check(TvRemote.key(KeyEvent.KEYCODE_ESCAPE), 0x70029);
        check(TvRemote.key(KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE), 0xc00cd);
        check(TvRemote.key(KeyEvent.KEYCODE_VOLUME_UP), 0);
        System.out.println("TV remote: OK");
    }
}
