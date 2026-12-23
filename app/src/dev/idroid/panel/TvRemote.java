// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.panel;

import android.view.KeyEvent;
import android.view.MotionEvent;

/** A TV has no digitizer. Its focus engine takes keyboard and consumer HID keys. */
final class TvRemote {
    static final int BACK = 0x70029, HOME = 0xc0060;
    private static final int SELECT = 0x70028, RIGHT = 0x7004f, LEFT = 0x70050,
            DOWN = 0x70051, UP = 0x70052, PLAY_PAUSE = 0xc00cd;
    private final int slop;
    private float x, y;
    private boolean tracking;

    TvRemote(int slop) { this.slop = slop; }

    static int key(int code) {
        switch (code) {
            case KeyEvent.KEYCODE_DPAD_UP: return UP;
            case KeyEvent.KEYCODE_DPAD_DOWN: return DOWN;
            case KeyEvent.KEYCODE_DPAD_LEFT: return LEFT;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return RIGHT;
            case KeyEvent.KEYCODE_DPAD_CENTER:
            case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_NUMPAD_ENTER: return SELECT;
            case KeyEvent.KEYCODE_ESCAPE: return BACK;
            case KeyEvent.KEYCODE_MOVE_HOME: return HOME;
            case KeyEvent.KEYCODE_SPACE:
            case KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE: return PLAY_PAUSE;
            default: return 0;
        }
    }

    int touch(int action, float px, float py, long elapsed, int longPress) {
        switch (action) {
            case MotionEvent.ACTION_DOWN:
                tracking = true;
                x = px;
                y = py;
                break;
            case MotionEvent.ACTION_POINTER_DOWN:
            case MotionEvent.ACTION_CANCEL:
                tracking = false;
                break;
            case MotionEvent.ACTION_UP:
                if (!tracking) break;
                tracking = false;
                float dx = px - x, dy = py - y;
                if (Math.max(Math.abs(dx), Math.abs(dy)) <= slop)
                    return elapsed >= longPress
                            ? HOME : SELECT;
                if (Math.abs(dx) > Math.abs(dy)) return dx > 0 ? RIGHT : LEFT;
                return dy > 0 ? DOWN : UP;
        }
        return 0;
    }
}
