// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.panel;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.util.function.IntConsumer;

/**
 * Around the TV's panel: the button that moves the picture between this screen and an external
 * display, the remote's Back and Home while it is there, and the dark this screen goes to while it is only the remote. The remote works in the
 * dark too, so a swipe is never lost to waking the screen.
 */
final class TvControls extends FrameLayout {
    private static final long DARK_AFTER_MS = 15_000;

    private final Activity activity;
    private final TextView button;
    private final LinearLayout keys;
    private final View cover;
    private final Runnable darken = () -> setDark(true);
    private boolean available, active, dark, touching;

    TvControls(Activity activity, View content, Runnable toggle, IntConsumer press) {
        super(activity);
        this.activity = activity;
        // The view that got the first finger keeps the whole gesture, even over the button.
        setMotionEventSplittingEnabled(false);
        addView(content);

        button = pill();
        button.setMaxWidth(dp(320));
        button.setMinHeight(dp(48));
        button.setVisibility(GONE);
        button.setOnClickListener(v -> toggle.run());
        // The top left is empty on tvOS's Home Screen, whose apps are along the bottom.
        LayoutParams at = new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT,
                Gravity.TOP | Gravity.START);
        at.setMarginStart(dp(28));
        at.topMargin = dp(28);
        addView(button, at);

        keys = new LinearLayout(activity);
        keys.setVisibility(GONE);
        addKey(R.string.tv_back, () -> press.accept(TvRemote.BACK));
        addKey(R.string.tv_home, () -> press.accept(TvRemote.HOME));
        LayoutParams below = new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        below.bottomMargin = dp(48);  // clear of Android's own gesture along the bottom
        addView(keys, below);

        cover = new View(activity);  // takes no touches: they go on to the remote
        cover.setBackgroundColor(Color.BLACK);
        cover.setVisibility(GONE);
        addView(cover);
    }

    private TextView pill() {
        TextView v = new TextView(activity);
        v.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        v.setTextColor(0xFFF5F5F7);
        v.setSingleLine(true);
        v.setEllipsize(TextUtils.TruncateAt.END);
        v.setGravity(Gravity.CENTER);
        v.setPadding(dp(16), 0, dp(16), 0);
        GradientDrawable shape = new GradientDrawable();
        shape.setColor(0xCC2C2C2E);
        shape.setCornerRadius(dp(28));
        v.setBackground(shape);
        return v;
    }

    private void addKey(int label, Runnable press) {
        TextView key = pill();
        key.setText(label);
        key.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        key.setOnClickListener(v -> {
            v.performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
            press.run();
        });
        LinearLayout.LayoutParams at = new LinearLayout.LayoutParams(dp(128), dp(56));
        at.leftMargin = at.rightMargin = dp(8);
        keys.addView(key, at);
    }

    void setExternalDisplay(boolean available, boolean active, String label) {
        boolean changed = this.active != active;
        this.available = available;
        this.active = active;
        if (available) {
            String name = label.isEmpty() ? activity.getString(R.string.tv_external_unnamed) : label;
            button.setText(active ? activity.getString(R.string.tv_show_here)
                    : activity.getString(R.string.tv_show_external, name));
        }
        if (changed) {
            setDark(false);
            schedule();
        }
        syncButton();
    }

    boolean isDark() {
        return dark;
    }

    @Override
    public boolean dispatchTouchEvent(MotionEvent e) {
        int action = e.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            touching = true;
            removeCallbacks(darken);
            setDark(false);  // the button stays away until the finger is up: it was not to be seen
        }
        boolean handled = super.dispatchTouchEvent(e);
        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
            touching = false;
            syncButton();
            schedule();
        }
        return handled;
    }

    @Override
    protected void onDetachedFromWindow() {
        removeCallbacks(darken);
        super.onDetachedFromWindow();
    }

    private void schedule() {
        removeCallbacks(darken);
        if (active && !touching) postDelayed(darken, DARK_AFTER_MS);
    }

    private void setDark(boolean on) {
        if (dark == on) return;
        dark = on;
        cover.setVisibility(on ? VISIBLE : GONE);
        WindowBrightness.setBlackout(activity, on);
        if (on || !touching) syncButton();
    }

    private void syncButton() {
        button.setVisibility(available && !dark ? VISIBLE : GONE);
        keys.setVisibility(active && !dark ? VISIBLE : GONE);
    }

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }
}
