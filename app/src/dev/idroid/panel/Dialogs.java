// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.panel;

import android.app.Activity;
import android.app.Dialog;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.DialogInterface;
import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.os.Build;
import android.util.DisplayMetrics;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.view.WindowMetrics;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/**
 * App-wide modal dialogs in the v0.1 minimalist palette: a flat dark/light card with a
 * subtle hairline border, no glass gradient or blur, and crisp semantic action buttons.
 */
final class Dialogs {
    static void blurBackdrop(View view, int radius) {
        // No-op under the v0.1 minimalist theme (flat dimmed backdrop, no blur).
    }

    static void unblurBackdrop(View view) {
        // No-op under the v0.1 minimalist theme.
    }
    private Dialogs() {
    }

    static Builder builder(Context context) {
        return new Builder(context);
    }

    /** Colour the positive button for an action that deletes data or stops a running system. */
    static Modal danger(Modal dialog) {
        return tint(dialog, DialogInterface.BUTTON_POSITIVE, R.color.error);
    }

    /** Recolour one of the dialog's buttons, e.g. a neutral "clear" action. */
    static Modal tint(Modal dialog, int whichButton, int colorRes) {
        if (dialog == null) return null;
        dialog.tintButton(whichButton, dialog.getContext().getColor(colorRes));
        return dialog;
    }

    static final class Builder {
        private final Context context;
        private CharSequence title;
        private CharSequence message;
        private CharSequence[] items;
        private DialogInterface.OnClickListener itemsListener;
        private View view;
        private ButtonSpec positive, negative, neutral;
        private DialogInterface.OnCancelListener cancelListener;
        private boolean cancelable = true;

        private static final class ButtonSpec {
            final CharSequence text;
            final DialogInterface.OnClickListener listener;
            ButtonSpec(CharSequence text, DialogInterface.OnClickListener listener) {
                this.text = text;
                this.listener = listener;
            }
        }

        Builder(Context context) {
            this.context = context;
        }

        Builder setTitle(int res) { title = context.getString(res); return this; }
        Builder setTitle(CharSequence value) { title = value; return this; }
        Builder setMessage(int res) { message = context.getString(res); return this; }
        Builder setMessage(CharSequence value) { message = value; return this; }
        Builder setView(View value) { view = value; return this; }
        Builder setCancelable(boolean value) { cancelable = value; return this; }
        Builder setOnCancelListener(DialogInterface.OnCancelListener listener) { cancelListener = listener; return this; }
        Builder setItems(CharSequence[] values, DialogInterface.OnClickListener listener) {
            items = values;
            itemsListener = listener;
            return this;
        }
        Builder setPositiveButton(int res, DialogInterface.OnClickListener listener) {
            positive = new ButtonSpec(context.getString(res), listener); return this;
        }
        Builder setPositiveButton(CharSequence text, DialogInterface.OnClickListener listener) {
            positive = new ButtonSpec(text, listener); return this;
        }
        Builder setNegativeButton(int res, DialogInterface.OnClickListener listener) {
            negative = new ButtonSpec(context.getString(res), listener); return this;
        }
        Builder setNegativeButton(CharSequence text, DialogInterface.OnClickListener listener) {
            negative = new ButtonSpec(text, listener); return this;
        }
        Builder setNeutralButton(int res, DialogInterface.OnClickListener listener) {
            neutral = new ButtonSpec(context.getString(res), listener); return this;
        }
        Builder setNeutralButton(CharSequence text, DialogInterface.OnClickListener listener) {
            neutral = new ButtonSpec(text, listener); return this;
        }

        Modal create() {
            return new Modal(context, this);
        }

        Modal show() {
            Modal modal = create();
            modal.show();
            return modal;
        }
    }

    static final class Modal extends Dialog {
        private final Context context;
        private final int accent, textPrimary, textSecondary, line;
        private final TextView titleView;
        private final TextView messageView;
        private final Button positive, negative, neutral;
        private final View backdrop;
        private final int cardWidth;
        private final MaxHeightScrollView bodyScroll;
        private final LinearLayout buttonBar;
        private final boolean hasButtonBar;

        Modal(Context context, Builder b) {
            super(context, R.style.Idroid_Dialog_Transparent);
            this.context = context;
            accent = ThemePrefs.accent(context);
            textPrimary = ThemePrefs.textPrimary(context);
            textSecondary = ThemePrefs.textSecondary(context);
            line = ThemePrefs.line(context);
            requestWindowFeature(Window.FEATURE_NO_TITLE);
            setCancelable(b.cancelable);
            if (b.cancelListener != null) setOnCancelListener(b.cancelListener);

            int[] windowSize = usableWindowSize();
            cardWidth = Math.max(0, Math.min(windowSize[0] - dp(24) * 2, dp(332)));

            FrameLayout root = new FrameLayout(context);
            root.setPadding(dp(24), dp(24), dp(24), dp(24));

            LinearLayout card = new LinearLayout(context);
            card.setOrientation(LinearLayout.VERTICAL);
            GradientDrawable bg = new GradientDrawable();
            bg.setColor(ThemePrefs.card(context));
            bg.setCornerRadius(dp(24));
            card.setBackground(bg);
            card.setClipToOutline(true);

            int count = (b.positive != null ? 1 : 0) + (b.neutral != null ? 1 : 0) + (b.negative != null ? 1 : 0);
            boolean hasItems = b.items != null;
            boolean hasMessage = b.message != null && b.message.length() > 0;
            boolean hasCustomBody = hasItems || b.view != null;

            LinearLayout content = new LinearLayout(context);
            content.setOrientation(LinearLayout.VERTICAL);
            int bottomInset = count > 0 ? dp(10) : dp(20);
            content.setPadding(dp(20), dp(19), dp(20), 0);
            card.addView(content, new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

            titleView = new TextView(context);
            titleView.setText(b.title == null ? "" : b.title);
            titleView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
            titleView.setTextColor(textPrimary);
            titleView.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
            titleView.setGravity(Gravity.START);
            titleView.setVisibility(b.title == null || b.title.length() == 0 ? View.GONE : View.VISIBLE);
            titleView.setPadding(dp(4), dp(2), dp(4), dp(12));
            content.addView(titleView, new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

            LinearLayout body = new LinearLayout(context);
            body.setOrientation(LinearLayout.VERTICAL);
            body.setPadding(dp(20), 0, dp(20), bottomInset);

            messageView = new TextView(context);
            messageView.setId(android.R.id.message);
            messageView.setText(b.message == null ? "" : b.message);
            messageView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
            messageView.setTextColor(textSecondary);
            messageView.setGravity(Gravity.START);
            messageView.setLineSpacing(0, 1.2f);
            messageView.setVisibility(hasMessage ? View.VISIBLE : View.GONE);
            body.addView(messageView, new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

            if (b.view != null) {
                if (b.view.getParent() instanceof ViewGroup) {
                    ((ViewGroup) b.view.getParent()).removeView(b.view);
                }
                LinearLayout.LayoutParams vlp = new LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
                vlp.topMargin = dp(14);
                body.addView(b.view, vlp);
            }

            if (b.items != null) {
                LinearLayout list = new LinearLayout(context);
                list.setOrientation(LinearLayout.VERTICAL);
                for (int i = 0; i < b.items.length; i++) {
                    final int which = i;
                    TextView row = new TextView(context);
                    row.setText(b.items[i]);
                    row.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
                    row.setTextColor(textPrimary);
                    row.setGravity(Gravity.CENTER_VERTICAL);
                    row.setMinHeight(dp(48));
                    row.setPadding(dp(6), dp(10), dp(6), dp(10));
                    row.setBackground(ripple());
                    row.setOnClickListener(v -> {
                        if (isShowing()) dismiss();
                        if (b.itemsListener != null) b.itemsListener.onClick(Modal.this, which);
                    });
                    list.addView(row, new LinearLayout.LayoutParams(
                            LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
                }
                LinearLayout.LayoutParams llp = new LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
                llp.topMargin = dp(8);
                body.addView(list, llp);
            }

            hasButtonBar = count > 0;
            bodyScroll = new MaxHeightScrollView(context, 0);
            bodyScroll.setVerticalScrollBarEnabled(false);
            bodyScroll.addView(body, new FrameLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
            content.addView(bodyScroll, new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

            positive = button(b.positive, DialogInterface.BUTTON_POSITIVE, true);
            neutral = button(b.neutral, DialogInterface.BUTTON_NEUTRAL, false);
            negative = button(b.negative, DialogInterface.BUTTON_NEGATIVE, false);
            if (neutral != null) neutral.setTextColor(accent);
            if (negative != null) negative.setTextColor(textSecondary);

            if (count > 0) {
                buttonBar = new LinearLayout(context);
                buttonBar.setGravity(Gravity.END | Gravity.CENTER_VERTICAL);
                buttonBar.setPadding(dp(16), dp(8), dp(16), dp(12));
                card.addView(buttonBar, new LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
                addButton(buttonBar, neutral, count);
                addButton(buttonBar, negative, count);
                addButton(buttonBar, positive, count);
                layoutButtonBar();
            } else {
                buttonBar = null;
            }
            updateBodyLimit();

            FrameLayout.LayoutParams clp = new FrameLayout.LayoutParams(
                    FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.WRAP_CONTENT);
            clp.gravity = Gravity.CENTER;
            clp.width = cardWidth;
            root.addView(card, clp);
            setContentView(root);
            root.addOnLayoutChangeListener((v, left, top, right, bottom,
                    oldLeft, oldTop, oldRight, oldBottom) -> {
                if (right - left != oldRight - oldLeft || bottom - top != oldBottom - oldTop) {
                    root.post(this::updateBodyLimit);
                }
            });

            Window w = getWindow();
            if (w != null) {
                w.setBackgroundDrawable(new ColorDrawable(0));
                w.setGravity(Gravity.CENTER);
                w.setWindowAnimations(R.style.Animation_Idroid_Dialog);
                WindowManager.LayoutParams lp = w.getAttributes();
                lp.width = WindowManager.LayoutParams.MATCH_PARENT;
                lp.height = WindowManager.LayoutParams.WRAP_CONTENT;
                lp.gravity = Gravity.CENTER;
                lp.dimAmount = 0.5f;
                lp.flags |= WindowManager.LayoutParams.FLAG_DIM_BEHIND;
                w.setAttributes(lp);
            }
            Activity owner = activityOf(context);
            if (owner != null) setOwnerActivity(owner);
            backdrop = null;
        }

        @Override
        protected void onStart() {
            super.onStart();
            updateBodyLimit();
        }

        @Override
        protected void onStop() {
            super.onStop();
        }

        private Button button(Builder.ButtonSpec spec, final int which, boolean primary) {
            if (spec == null) return null;
            Button button = new Button(context);
            button.setAllCaps(false);
            button.setText(spec.text);
            button.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
            button.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
            button.setMinHeight(0);
            button.setMinimumHeight(dp(40));
            button.setMinimumWidth(0);
            button.setPadding(dp(16), dp(8), dp(16), dp(8));
            button.setGravity(Gravity.CENTER);
            button.setStateListAnimator(null);
            button.setBackground(buttonBackground(accent));
            button.setTextColor(accent);
            button.setOnClickListener(v -> {
                if (isShowing()) dismiss();
                if (spec.listener != null) spec.listener.onClick(Modal.this, which);
            });
            return button;
        }

        private void addButton(LinearLayout parent, Button button, int count) {
            if (button == null) return;
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            if (parent.getChildCount() > 0) lp.leftMargin = dp(4);
            parent.addView(button, lp);
        }

        /**
         * Stack the actions vertically when their natural widths (plus the bar's own
         * padding and the inter-button gaps) exceed the card's inner width, so a narrow
         * screen or a long translation can never clip the positive action off the edge.
         * Re-run after every layout: font-scale changes re-measure wider.
         */
        private void layoutButtonBar() {
            if (buttonBar == null) return;
            int available = Math.max(0, cardWidth - dp(16) * 2);
            int totalWidth = 0;
            for (int i = 0; i < buttonBar.getChildCount(); i++) {
                View child = buttonBar.getChildAt(i);
                child.measure(
                        View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED),
                        View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED));
                totalWidth += child.getMeasuredWidth() + (i > 0 ? dp(4) : 0);
            }
            boolean stacked = totalWidth > available;
            buttonBar.setOrientation(stacked ? LinearLayout.VERTICAL : LinearLayout.HORIZONTAL);
            for (int i = 0; i < buttonBar.getChildCount(); i++) {
                View child = buttonBar.getChildAt(i);
                LinearLayout.LayoutParams lp = (LinearLayout.LayoutParams) child.getLayoutParams();
                lp.leftMargin = stacked ? 0 : (i > 0 ? dp(4) : 0);
                lp.topMargin = stacked && i > 0 ? dp(4) : 0;
                if (stacked) lp.width = LinearLayout.LayoutParams.MATCH_PARENT;
                else if (lp.width == LinearLayout.LayoutParams.MATCH_PARENT)
                    lp.width = LinearLayout.LayoutParams.WRAP_CONTENT;
                child.setLayoutParams(lp);
            }
            buttonBar.requestLayout();
        }

        /** The action bar's measured height at the card width (0 when there are no actions). */
        private int actionBarHeight() {
            if (buttonBar == null) return 0;
            buttonBar.measure(
                    View.MeasureSpec.makeMeasureSpec(cardWidth, View.MeasureSpec.EXACTLY),
                    View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED));
            return buttonBar.getMeasuredHeight();
        }

        Button getButton(int whichButton) {
            if (whichButton == DialogInterface.BUTTON_POSITIVE) return positive;
            if (whichButton == DialogInterface.BUTTON_NEGATIVE) return negative;
            if (whichButton == DialogInterface.BUTTON_NEUTRAL) return neutral;
            return null;
        }

        void tintButton(int whichButton, int color) {
            Button button = getButton(whichButton);
            if (button == null) return;
            button.setTextColor(color);
            button.setBackground(buttonBackground(color));
        }

        public void setTitle(CharSequence value) {
            titleView.setText(value == null ? "" : value);
            titleView.setVisibility(value == null || value.length() == 0 ? View.GONE : View.VISIBLE);
            updateBodyLimit();
        }

        void setMessage(CharSequence value) {
            messageView.setText(value == null ? "" : value);
            messageView.setVisibility(value == null || value.length() == 0 ? View.GONE : View.VISIBLE);
        }

        private android.graphics.drawable.Drawable buttonBackground(int color) {
            GradientDrawable shape = new GradientDrawable();
            shape.setColor(Color.TRANSPARENT);
            int rippleColor = (color & 0x00FFFFFF) | 0x26000000;
            return new RippleDrawable(ColorStateList.valueOf(rippleColor), shape, null);
        }

        private RippleDrawable ripple() {
            int rippleColor = (accent & 0x00FFFFFF) | 0x26000000;
            GradientDrawable shape = new GradientDrawable();
            shape.setColor(Color.TRANSPARENT);
            return new RippleDrawable(ColorStateList.valueOf(rippleColor), shape, null);
        }

        private int dp(float v) {
            return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v,
                    context.getResources().getDisplayMetrics()));
        }

        /**
         * Reserves the card's margins, title (measured after wrapping at the card width) and
         * the measured action bar before giving the rest of the window height to the body
         * scroller, so a stacked or large-font action bar can never push the dialog off-screen.
         */
        private void updateBodyLimit() {
            int titleHeight = 0;
            if (titleView.getVisibility() == View.VISIBLE) {
                int titleWidth = Math.max(0, cardWidth - dp(20) * 2);
                titleView.measure(
                        View.MeasureSpec.makeMeasureSpec(titleWidth, View.MeasureSpec.AT_MOST),
                        View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED));
                titleHeight = titleView.getMeasuredHeight();
            }
            layoutButtonBar();
            int reserved = dp(24) * 2 + dp(19) + titleHeight + actionBarHeight() + dp(4);
            bodyScroll.setMaxHeight(Math.max(0, usableWindowSize()[1] - reserved));
        }

        private int[] usableWindowSize() {
            WindowManager wm = (WindowManager) context.getSystemService(Context.WINDOW_SERVICE);
            if (wm != null) {
                if (Build.VERSION.SDK_INT >= 30) {
                    WindowMetrics metrics = wm.getCurrentWindowMetrics();
                    Rect bounds = metrics.getBounds();
                    Insets insets = metrics.getWindowInsets().getInsets(
                            WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
                    return new int[] {
                            Math.max(0, bounds.width() - insets.left - insets.right),
                            Math.max(0, bounds.height() - insets.top - insets.bottom)
                    };
                }
                DisplayMetrics metrics = new DisplayMetrics();
                wm.getDefaultDisplay().getMetrics(metrics);
                return new int[] {metrics.widthPixels, metrics.heightPixels};
            }
            DisplayMetrics metrics = context.getResources().getDisplayMetrics();
            return new int[] {metrics.widthPixels, metrics.heightPixels};
        }

        private static Activity activityOf(Context context) {
            Context c = context;
            while (c instanceof ContextWrapper) {
                if (c instanceof Activity) return (Activity) c;
                c = ((ContextWrapper) c).getBaseContext();
            }
            return null;
        }
    }

    /** Wraps a ScrollView that sizes to its content but never grows past the room above the buttons. */
    private static final class MaxHeightScrollView extends ScrollView {
        private int maxHeight;

        MaxHeightScrollView(Context context, int maxHeight) {
            super(context);
            this.maxHeight = maxHeight;
        }

        void setMaxHeight(int value) {
            value = Math.max(0, value);
            if (maxHeight == value) return;
            maxHeight = value;
            requestLayout();
        }

        @Override
        protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
            int mode = MeasureSpec.getMode(heightMeasureSpec);
            int size = MeasureSpec.getSize(heightMeasureSpec);
            if (mode == MeasureSpec.UNSPECIFIED) {
                heightMeasureSpec = MeasureSpec.makeMeasureSpec(maxHeight, MeasureSpec.AT_MOST);
            } else {
                heightMeasureSpec = MeasureSpec.makeMeasureSpec(Math.min(size, maxHeight), mode);
            }
            super.onMeasure(widthMeasureSpec, heightMeasureSpec);
        }
    }
}