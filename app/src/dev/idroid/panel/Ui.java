// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.app.Activity;
import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityNodeInfo;
import android.widget.Button;
import android.widget.CompoundButton;
import android.widget.FrameLayout;
import android.widget.ImageButton;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.TextView;

/**
 * The one card-and-row kit the settings and the first-run guide are built from, so that a
 * new setting or a new step looks like every other. Colours come from res/values/colors.xml
 * and the sizes below; nothing here draws a colour of its own.
 *
 * The pieces the two screens share: a card of rows ({@link #card}), a row ({@link #row}),
 * a line of a check ({@link #check}), a block of code ({@link #code}), a button
 * ({@link #button}), and a bar of progress ({@link #progress}). The first-run guide's own
 * layout helpers ({@link #text}, {@link #paragraph}, {@link #label}) ride along, because the
 * guide is nothing but these.
 */
final class Ui {
    final Activity a;
    final int bg, card, line, textPrimary, textSecondary, accent, ok, info, warn, error;
    /** The card's corner, and how tall a row stands. */
    private final int radius, rowHeight;

    Ui(Activity a) {
        this.a = a;
        bg = ThemePrefs.bg(a);
        card = ThemePrefs.card(a);
        line = ThemePrefs.line(a);
        textPrimary = ThemePrefs.textPrimary(a);
        textSecondary = ThemePrefs.textSecondary(a);
        accent = ThemePrefs.accent(a);
        ok = ThemePrefs.ok(a);
        info = ThemePrefs.info(a);
        warn = a.getColor(R.color.warn);
        error = a.getColor(R.color.error);
        radius = dp(16);
        rowHeight = dp(56);
    }

    int dp(float v) {
        return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, a.getResources().getDisplayMetrics()));
    }

    private static int shade(int color, float blackRatio) {
        int a = Color.alpha(color);
        int r = (int) (Color.red(color) * (1f - blackRatio));
        int g = (int) (Color.green(color) * (1f - blackRatio));
        int b = (int) (Color.blue(color) * (1f - blackRatio));
        return Color.argb(a, r, g, b);
    }

    private static int tint(int color, float whiteRatio) {
        int a = Color.alpha(color);
        int r = (int) (Color.red(color) + (255 - Color.red(color)) * whiteRatio);
        int g = (int) (Color.green(color) + (255 - Color.green(color)) * whiteRatio);
        int b = (int) (Color.blue(color) + (255 - Color.blue(color)) * whiteRatio);
        return Color.argb(a, r, g, b);
    }

    /**
     * Keeps a page's single column to a comfortable width on a large screen: a list stretched
     * over a tablet reads worse than one with margins. Below that width nothing changes.
     */
    void column(LinearLayout body) {
        if (a.getResources().getConfiguration().screenWidthDp <= 600) return;
        int width = dp(600);
        ViewGroup.LayoutParams existing = body.getLayoutParams();
        if (existing instanceof FrameLayout.LayoutParams) {
            FrameLayout.LayoutParams p = (FrameLayout.LayoutParams) existing;
            p.width = width;
            p.gravity = Gravity.CENTER_HORIZONTAL;
            body.setLayoutParams(p);
        } else if (existing instanceof LinearLayout.LayoutParams) {
            LinearLayout.LayoutParams p = (LinearLayout.LayoutParams) existing;
            p.width = width;
            p.gravity = Gravity.CENTER_HORIZONTAL;
            body.setLayoutParams(p);
        } else {
            FrameLayout.LayoutParams p = new FrameLayout.LayoutParams(
                    width, ViewGroup.LayoutParams.WRAP_CONTENT);
            p.gravity = Gravity.CENTER_HORIZONTAL;
            body.setLayoutParams(p);
        }
    }

    /** The guide's words, for the device the app is now (Device.words). */
    CharSequence words(CharSequence s) {
        return Device.current(a).words(s);
    }

    // ---- text ----

    /** A plain label in the given size and colour. */
    TextView label(LinearLayout parent, CharSequence s, float sp, int color) {
        TextView t = new TextView(a);
        t.setText(s);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        t.setTextColor(color);
        t.setLineSpacing(0, 1.15f);
        parent.addView(t);
        return t;
    }

    /** A line of the guide's prose, spaced from what is above it by {@code top}. */
    TextView text(LinearLayout parent, CharSequence s, float sp, int color, int top) {
        TextView t = new TextView(a);
        t.setText(words(s));
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        t.setTextColor(color);
        t.setLineSpacing(0, 1.2f);
        parent.addView(t, wrap(top));
        return t;
    }

    /** A grey paragraph under a card (the about and license pages). */
    void paragraph(LinearLayout parent, CharSequence s) {
        TextView t = label(parent, s, 14, textSecondary);
        t.setPadding(dp(4), dp(16), dp(4), 0);
    }

    // ---- cards and rows ----

    /** A card of rows, with a heading above it if one is given. Added to {@code body}. */
    LinearLayout card(LinearLayout body, String heading) {
        return card(body, heading, 0);
    }

    /**
     * A grouped container of M3E segmented items: each row has its own rounded surface with a
     * 2dp gap showing the canvas between items (16dp outer corners, 4dp inner corners).
     * When {@code stroke} is non-zero (e.g. a framed warning), the group stays one single card.
     */
    LinearLayout card(LinearLayout body, String heading, int stroke) {
        if (heading != null) {
            TextView h = label(body, heading, 12.5f, accent);
            h.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
            h.setPadding(dp(16), dp(18), dp(16), dp(4));
            h.setTag("setting:" + heading);
        }
        LinearLayout g = new LinearLayout(a);
        g.setOrientation(LinearLayout.VERTICAL);
        if (stroke != 0) {
            g.setTag("framed_card");
            GradientDrawable bgDrawable = new GradientDrawable();
            bgDrawable.setColor(card);
            bgDrawable.setCornerRadius(radius);
            bgDrawable.setStroke(dp(2), stroke);
            g.setBackground(bgDrawable);
            g.setClipToOutline(true);
        }
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(heading != null ? 4 : 12);
        body.addView(g, lp);
        return g;
    }

    /** Add a custom composite block (such as the theme selector or brightness slider) as one segmented item. */
    void addGroupItem(LinearLayout group, View item) {
        item.setTag(item.getTag() != null ? item.getTag() : "group_item");
        group.addView(item);
        scheduleGroupShapes(group);
    }

    /** Mark a view as a segmented group item; its corner radii follow once the group settles. */
    private void addRowToGroup(LinearLayout group, View row) {
        if ("framed_card".equals(group.getTag())) {
            if (group.getChildCount() > 0) separator(group);
            group.addView(row);
            return;
        }
        if (row.getTag() == null) row.setTag("group_item");
        group.addView(row);
        scheduleGroupShapes(group);
    }

    /**
     * Defer the corner recompute to the next layout pass instead of rebuilding every preceding
     * row's background on each insertion. Live search adds up to 80 rows per keystroke: running
     * the full walk per insert is O(n²) drawable allocations on the UI thread; posting one
     * coalesced update per group makes the whole page build O(n).
     */
    private void scheduleGroupShapes(LinearLayout group) {
        if (Boolean.TRUE.equals(group.getTag(R.id.tag_group_shapes))) return;
        group.setTag(R.id.tag_group_shapes, Boolean.TRUE);
        group.post(() -> {
            group.setTag(R.id.tag_group_shapes, null);
            updateGroupShapes(group);
        });
    }

    private boolean isGroupItem(View v) {
        return !"footer".equals(v.getTag()) && !"home_separator".equals(v.getTag());
    }

    void updateGroupShapes(LinearLayout group) {
        if ("framed_card".equals(group.getTag())) return;
        int total = 0;
        for (int i = 0; i < group.getChildCount(); i++) {
            if (isGroupItem(group.getChildAt(i))) total++;
        }
        int idx = 0;
        float outer = dp(16), inner = dp(4);
        int rippleColor = (textPrimary & 0x00FFFFFF) | 0x22000000;
        for (int i = 0; i < group.getChildCount(); i++) {
            View child = group.getChildAt(i);
            if (!isGroupItem(child)) continue;
            float topR = (idx == 0) ? outer : inner;
            float botR = (idx == total - 1) ? outer : inner;
            GradientDrawable bg = new GradientDrawable();
            bg.setColor(card);
            bg.setCornerRadii(new float[] {topR, topR, topR, topR, botR, botR, botR, botR});
            boolean clickable = child.isClickable();
            if (clickable) {
                GradientDrawable mask = new GradientDrawable();
                mask.setColor(Color.WHITE);
                mask.setCornerRadii(new float[] {topR, topR, topR, topR, botR, botR, botR, botR});
                child.setBackground(new RippleDrawable(ColorStateList.valueOf(rippleColor), bg, mask));
            } else {
                child.setBackground(bg);
            }
            ViewGroup.LayoutParams rawLp = child.getLayoutParams();
            if (rawLp instanceof LinearLayout.LayoutParams) {
                LinearLayout.LayoutParams lp = (LinearLayout.LayoutParams) rawLp;
                lp.topMargin = idx == 0 ? 0 : dp(2);
                child.setLayoutParams(lp);
            }
            idx++;
        }
    }

    /**
     * A native Android row: label, optional detail, optional info button. No trailing chevron.
     */
    TextView row(LinearLayout group, String label, String detail, View.OnClickListener click) {
        return row(group, label, detail, 0, click);
    }

    /** An optional help message, opened independently of the row's action. */
    TextView row(LinearLayout group, String label, String detail, int help, View.OnClickListener click) {
        LinearLayout r = createRow(label, detail, null, dp(12), dp(16), click);
        TextView d = detail != null ? (TextView) ((LinearLayout) r.getChildAt(0)).getChildAt(1) : null;
        if (help == 0) {
            addRowToGroup(group, r);
        } else {
            LinearLayout actions = new LinearLayout(a);
            if (label != null) actions.setTag("setting:" + label);
            actions.setGravity(Gravity.CENTER_VERTICAL);
            actions.addView(r, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
            ImageButton info = new ImageButton(a);
            info.setBackground(ripple());
            info.setImageResource(R.drawable.ic_ui_info);
            info.setScaleType(ImageButton.ScaleType.CENTER_INSIDE);
            info.setColorFilter(textSecondary);
            info.setContentDescription(a.getString(R.string.settings_help_button, label));
            info.setTooltipText(info.getContentDescription());
            info.setOnClickListener(v -> Dialogs.builder(a)
                    .setTitle(label).setMessage(help).setPositiveButton(android.R.string.ok, null).show());
            actions.addView(info, new LinearLayout.LayoutParams(dp(48), dp(48)));
            // Clip the inner row ripple cleanly against the group item's rounded background.
            actions.setClipToOutline(true);
            addRowToGroup(group, actions);
        }
        return d;
    }

    /**
     * A row that carries a view on its right (a switch, a value): the label on the left, the
     * control on the right, the whole row tappable if asked.
     */
    void controlRow(LinearLayout group, String label, String detail, View control,
                    View.OnClickListener click) {
        addRowToGroup(group, createRow(label, detail, control, dp(10), dp(16), click));
    }

    /** Native Android home row: monochrome icon aligned to keyline, no trailing chevron. */
    TextView leadingRow(LinearLayout group, int iconRes, int color,
                        String title, String detail, String value, View.OnClickListener click) {
        LinearLayout trailing = null;
        if (value != null && !value.isEmpty()) {
            trailing = new LinearLayout(a);
            trailing.setGravity(Gravity.CENTER_VERTICAL);
            TextView valueView = label(trailing, value, 14, textSecondary);
            valueView.setMaxWidth(dp(168));
            valueView.setSingleLine(true);
            valueView.setEllipsize(android.text.TextUtils.TruncateAt.END);
        }
        LinearLayout row = createRow(title, detail, trailing, dp(13), dp(16), click);
        ImageView leading = new ImageView(a);
        leading.setImageResource(iconRes);
        boolean destructive = color == error || color == 0xFFFF3B30;
        leading.setColorFilter(destructive ? error : textSecondary);
        leading.setScaleType(ImageView.ScaleType.CENTER_INSIDE);
        LinearLayout.LayoutParams iconParams = new LinearLayout.LayoutParams(dp(24), dp(24));
        iconParams.rightMargin = dp(20);
        row.addView(leading, 0, iconParams);
        addRowToGroup(group, row);
        return detail != null
                ? (TextView) ((LinearLayout) row.getChildAt(1)).getChildAt(1)
                : null;
    }

    LinearLayout createRow(String label, String detail, View trailing,
                           int padV, int padRight, View.OnClickListener click) {
        LinearLayout r = new LinearLayout(a);
        if (label != null) r.setTag("setting:" + label);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setPadding(dp(16), padV, padRight, padV);
        r.setMinimumHeight(rowHeight);
        if (click != null) {
            r.setBackground(ripple());
            r.setOnClickListener(click);
        }
        LinearLayout texts = new LinearLayout(a);
        texts.setOrientation(LinearLayout.VERTICAL);
        TextView titleView = label(texts, label, 16, textPrimary);
        titleView.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        if (detail != null) {
            TextView detailView = label(texts, detail, 12.5f, textSecondary);
            detailView.setLineSpacing(0, 1.2f);
            LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            dlp.topMargin = dp(2);
            detailView.setLayoutParams(dlp);
        }
        r.addView(texts, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        if (trailing != null) r.addView(trailing);
        return r;
    }

    /**
     * A row that is on or off: the label and its explanation on the left, a switch on the
     * right, and a tap anywhere on the row flipping it. What the settings use for a choice
     * with two states, instead of a row whose detail words change.
     */
    Switch switchRow(LinearLayout group, String label, String detail, boolean on,
                     CompoundButton.OnCheckedChangeListener changed) {
        Switch toggle = new Switch(a);
        toggle.setChecked(on);
        toggle.setOnCheckedChangeListener(changed);
        controlRow(group, label, detail, toggle, v -> toggle.toggle());
        return toggle;
    }

    /** A grey note at the foot of a group: sits cleanly on the canvas below the items. */
    void footer(LinearLayout card, CharSequence note) {
        TextView t = label(card, note, 12, textSecondary);
        t.setLineSpacing(0, 1.3f);
        t.setTag("footer");
        t.setPadding(dp(16), dp(6), dp(16), dp(4));
    }

    /** The verdict of a check row, named independently of any palette colour. */
    enum Verdict { OK, WARN, ERROR, INFO }

    /**
     * A line of a check: a typographic mark for the verdict, the label, and the finding.
     * The glyph follows {@code verdict}, never the colour: info and ok share a palette
     * value, so deriving the mark from the colour would show a success tick for a step
     * that is still to do.
     */
    void check(LinearLayout body, CharSequence label, String finding, int color, Verdict verdict) {
        LinearLayout row = new LinearLayout(a);
        row.setTag("setting:" + label);
        TextView mark = new TextView(a);
        mark.setText(verdict == Verdict.OK ? "✓" : verdict == Verdict.ERROR ? "✕"
                : verdict == Verdict.WARN ? "!" : "i");
        mark.setTextColor(color);
        mark.setTextSize(TypedValue.COMPLEX_UNIT_SP, 18);
        mark.setTypeface(Typeface.DEFAULT_BOLD);
        mark.setMinWidth(dp(28));
        row.addView(mark);
        LinearLayout words = new LinearLayout(a);
        words.setOrientation(LinearLayout.VERTICAL);
        TextView l = new TextView(a);
        l.setText(words(label));
        l.setTextColor(textPrimary);
        l.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        l.setTypeface(Typeface.DEFAULT_BOLD);
        words.addView(l);
        TextView f = new TextView(a);
        f.setText(words(finding));
        f.setTextColor(verdict == Verdict.OK ? textSecondary : color);
        f.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        words.addView(f);
        row.addView(words, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        body.addView(row, wrap(dp(16)));
    }

    /** Colour-only overload, kept for callers that pass a verdict colour: the glyph
     *  follows the colour exactly as before (ok/error are unambiguous), and every other
     *  colour reads as a warning. New callers should pass an explicit {@link Verdict}. */
    void check(LinearLayout body, CharSequence label, String finding, int color) {
        check(body, label, finding, color,
                color == ok ? Verdict.OK : color == error ? Verdict.ERROR : Verdict.WARN);
    }

    /**
     * A row of a card that says something rather than going somewhere: its label and a line
     * under it, with no chevron and nothing to tap (the start notice's "what to expect").
     */
    void noteRow(LinearLayout group, CharSequence title, CharSequence detail) {
        LinearLayout r = new LinearLayout(a);
        r.setOrientation(LinearLayout.VERTICAL);
        r.setPadding(dp(16), dp(12), dp(16), dp(12));
        TextView l = label(r, title, 16, textPrimary);
        l.setTypeface(Typeface.DEFAULT_BOLD);
        l.setText(words(title));
        if (detail != null) {
            TextView d = label(r, detail, 14, warn);
            d.setText(words(detail));
        }
        addRowToGroup(group, r);
    }

    /** A block of code: monospaced, selectable, on the card's own colour. */
    TextView code(LinearLayout parent, String s) {
        TextView t = new TextView(a);
        t.setText(s);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        t.setTextColor(textPrimary);
        t.setLineSpacing(0, 1.2f);
        t.setTypeface(Typeface.MONOSPACE);
        t.setTextIsSelectable(true);
        GradientDrawable bgDrawable = new GradientDrawable();
        bgDrawable.setColor(card);
        bgDrawable.setCornerRadius(dp(8));
        t.setBackground(bgDrawable);
        t.setPadding(dp(12), dp(10), dp(12), dp(10));
        parent.addView(t, wrap(dp(12)));
        return t;
    }

    /** A bar of progress, from 0 to 1000 (a permille), added to {@code parent}. */
    ProgressBar progress(LinearLayout parent, int top) {
        ProgressBar p = new ProgressBar(a, null, android.R.attr.progressBarStyleHorizontal);
        p.setMax(1000);
        p.setProgressTintList(ColorStateList.valueOf(accent));
        p.setProgressBackgroundTintList(ColorStateList.valueOf(line));
        parent.addView(p, wrap(top));
        return p;
    }

    // ---- buttons (the guide's own) ----

    /** A secondary button: the card's colour, the accent's words. */
    Button button(LinearLayout parent, String label, View.OnClickListener click) {
        Button b = new Button(a);
        b.setText(words(label));
        b.setAllCaps(false);
        b.setOnClickListener(click);
        b.setBackgroundTintList(ColorStateList.valueOf(card));
        b.setTextColor(accent);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(8);
        lp.rightMargin = dp(8);
        parent.addView(b, lp);
        return b;
    }

    /** The guide's forward button: filled with the accent. */
    void primary(Button b) {
        b.setAllCaps(false);
        b.setBackgroundTintList(ColorStateList.valueOf(accent));
        b.setTextColor(Color.BLACK);
        b.setMinWidth(dp(120));
    }

    /** The guide's back button: flat, in the secondary grey. */
    void flat(Button b) {
        b.setAllCaps(false);
        b.setBackgroundTintList(ColorStateList.valueOf(bg));
        b.setTextColor(textSecondary);
    }

    // ---- the pieces both screens reach for ----

    /** A full-width layout parameter with a top margin. */
    LinearLayout.LayoutParams wrap(int top) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = top;
        return lp;
    }

    /** The hairline above a row, inset from the card's edge, when the card already has one. */
    private void separator(LinearLayout group) {
        separator(group, dp(16));
    }

    private void separator(LinearLayout group, int leftMarginPx) {
        if (group.getChildCount() == 0) return;
        View v = new View(a);
        v.setTag("home_separator");
        v.setBackgroundColor(line);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 1);
        lp.leftMargin = leftMarginPx;
        group.addView(v, lp);
    }

    private ImageView chevron() {
        ImageView chevron = new ImageView(a);
        chevron.setImageResource(R.drawable.ic_ui_chevron);
        chevron.setColorFilter(textSecondary);
        chevron.setScaleType(ImageView.ScaleType.CENTER_INSIDE);
        chevron.setPadding(dp(8), 0, 0, dp(2));
        // The row's own words say where it goes; the glyph itself is punctuation to a reader.
        chevron.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        return chevron;
    }

    private Drawable ripple() {
        int rippleColor = (textPrimary & 0x00FFFFFF) | 0x22000000;
        return new RippleDrawable(ColorStateList.valueOf(rippleColor), null,
                new ColorDrawable(textPrimary));
    }

    // ---- the glass sheet (the install history, the guest quick actions) ----

    /**
     * The rounded sheet a dialog floats on: the palette's glass, a hairline round it. The
     * install history and the guest quick actions both use this one, so the two read alike.
     */
    GradientDrawable sheet(int radius) {
        return glass(radius, a.getColor(R.color.glass_top), a.getColor(R.color.glass_bottom),
                a.getColor(R.color.glass_line));
    }

    /**
     * A rounded sheet of the two colours (top then bottom): a tile, a card, a dialog's back.
     */
    static GradientDrawable glass(int radius, int top, int bottom) {
        return glass(radius, top, bottom, 0x77ffffff);
    }

    private static GradientDrawable glass(int radius, int top, int bottom, int stroke) {
        GradientDrawable bgDrawable = new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM,
                new int[] {top, bottom});
        bgDrawable.setCornerRadius(radius);
        bgDrawable.setStroke(1, stroke);
        return bgDrawable;
    }

    /**
     * Native Android centered single-choice dialog with left RadioButtons and a right-aligned
     * borderless cancel action.
     */
    android.app.Dialog choose(CharSequence title, String[] labels, int checked, ChoiceChoice picked) {
        final android.app.Dialog dialog = new android.app.Dialog(a, R.style.Idroid_Dialog_Transparent);
        dialog.requestWindowFeature(android.view.Window.FEATURE_NO_TITLE);
        dialog.setCanceledOnTouchOutside(true);

        FrameLayout wrap = new FrameLayout(a);
        wrap.setPadding(dp(24), dp(24), dp(24), dp(24));

        LinearLayout cardBox = new LinearLayout(a);
        cardBox.setOrientation(LinearLayout.VERTICAL);
        GradientDrawable cardBg = new GradientDrawable();
        cardBg.setColor(card);
        cardBg.setCornerRadius(dp(24));
        cardBox.setBackground(cardBg);
        cardBox.setClipToOutline(true);
        cardBox.setPadding(0, dp(20), 0, dp(12));

        if (title != null && title.length() > 0) {
            TextView head = new TextView(a);
            head.setText(title);
            head.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
            head.setTextColor(textPrimary);
            head.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
            head.setGravity(Gravity.START);
            head.setPadding(dp(24), 0, dp(24), dp(12));
            cardBox.addView(head);
        }

        ScrollView choices = new ScrollView(a);
        choices.setVerticalScrollBarEnabled(false);
        LinearLayout list = new LinearLayout(a);
        list.setOrientation(LinearLayout.VERTICAL);
        choices.addView(list, new FrameLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT));
        if (labels.length > 8) {
            // Let the list shrink in short windows, keeping the title and Cancel visible.
            cardBox.addView(choices, new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, dp(52 * 8), 1));
        } else {
            cardBox.addView(choices, new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        }

        ColorStateList radioTint = new ColorStateList(
                new int[][] {
                        new int[] {android.R.attr.state_checked},
                        new int[] {}
                },
                new int[] {accent, textSecondary}
        );

        for (int i = 0; i < labels.length; i++) {
            final int which = i;
            boolean selected = i == checked;
            LinearLayout row = new LinearLayout(a);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setMinimumHeight(dp(50));
            row.setPadding(dp(18), dp(6), dp(24), dp(6));
            row.setBackground(ripple());
            row.setContentDescription(labels[i]);
            row.setSelected(selected);
            // The row is what a screen reader lands on: give it the radio-button's class
            // name and checked state, as the old accessibility delegate did, or the
            // single-choice semantics live only on a decorative, unfocusable child.
            row.setAccessibilityDelegate(new android.view.View.AccessibilityDelegate() {
                @Override
                public void onInitializeAccessibilityNodeInfo(View host,
                        android.view.accessibility.AccessibilityNodeInfo info) {
                    super.onInitializeAccessibilityNodeInfo(host, info);
                    info.setClassName(android.widget.RadioButton.class.getName());
                    info.setCheckable(true);
                    info.setChecked(host.isSelected());
                    info.setClickable(true);
                }
            });

            android.widget.RadioButton radio = new android.widget.RadioButton(a);
            radio.setChecked(selected);
            radio.setButtonTintList(radioTint);
            radio.setClickable(false);
            radio.setFocusable(false);
            radio.setBackground(null);
            radio.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);
            LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            rlp.rightMargin = dp(12);
            row.addView(radio, rlp);

            TextView label = new TextView(a);
            label.setText(labels[i]);
            label.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
            label.setTextColor(textPrimary);
            row.addView(label, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));

            row.setOnClickListener(v -> {
                radio.setChecked(true);
                if (dialog.isShowing()) dialog.dismiss();
                picked.onChoice(which);
            });
            list.addView(row, new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        }

        LinearLayout footerBar = new LinearLayout(a);
        footerBar.setOrientation(LinearLayout.HORIZONTAL);
        footerBar.setGravity(Gravity.END | Gravity.CENTER_VERTICAL);
        footerBar.setPadding(dp(16), dp(8), dp(16), 0);
        Button cancel = new Button(a);
        cancel.setText(android.R.string.cancel);
        cancel.setAllCaps(false);
        cancel.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        cancel.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        cancel.setTextColor(accent);
        cancel.setBackground(ripple());
        cancel.setStateListAnimator(null);
        cancel.setPadding(dp(16), dp(8), dp(16), dp(8));
        cancel.setOnClickListener(v -> dialog.dismiss());
        footerBar.addView(cancel);
        cardBox.addView(footerBar);

        FrameLayout.LayoutParams cardLp = new FrameLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        cardLp.gravity = Gravity.CENTER;
        wrap.addView(cardBox, cardLp);
        dialog.setContentView(wrap);

        android.view.Window w = dialog.getWindow();
        if (w != null) {
            w.setBackgroundDrawable(new ColorDrawable(0));
            w.setGravity(Gravity.CENTER);
            w.setWindowAnimations(R.style.Animation_Idroid_Dialog);
            android.view.WindowManager.LayoutParams lp = w.getAttributes();
            lp.width = android.view.WindowManager.LayoutParams.MATCH_PARENT;
            lp.height = android.view.WindowManager.LayoutParams.WRAP_CONTENT;
            lp.gravity = Gravity.CENTER;
            lp.dimAmount = 0.5f;
            lp.flags |= android.view.WindowManager.LayoutParams.FLAG_DIM_BEHIND;
            w.setAttributes(lp);
        }
        dialog.show();
        return dialog;
    }

    interface ChoiceChoice {
        void onChoice(int which);
    }
}
