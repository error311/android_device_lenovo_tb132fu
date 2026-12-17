package org.purepixel.arch;

import android.app.Activity;
import android.content.res.ColorStateList;
import android.content.res.Configuration;
import android.graphics.Outline;
import android.graphics.Typeface;
import android.graphics.drawable.ScaleDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.LayerDrawable;
import android.graphics.drawable.RippleDrawable;
import android.text.Layout;
import android.view.Gravity;
import android.view.View;
import android.view.ViewOutlineProvider;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import static android.view.ViewGroup.LayoutParams.MATCH_PARENT;
import static android.view.ViewGroup.LayoutParams.WRAP_CONTENT;

/** Shared sizing, shapes and colors for the tablet and narrow split-screen views. */
final class ArchUi {
    final Activity host;
    final boolean night, narrow, columns, compact, inlineUpdates;
    final int paper, surface, ink, muted, blue, onBlue, soft, line, track, bad, caution;
    final int bodyPixels, gutter;
    final float density;

    ArchUi(Activity host, int availablePixels) {
        this.host = host;
        Configuration config = host.getResources().getConfiguration();
        night = (config.uiMode & Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES;
        density = host.getResources().getDisplayMetrics().density;
        int width = Math.round(availablePixels / density);
        int edge = width < 580 ? 16 : width < 900 ? 24 : 36;
        bodyPixels = Math.max(1, Math.min(dp(1144), availablePixels - dp(edge * 2)));
        int bodyWidth = Math.max(1, Math.round(bodyPixels / density));
        int readable = (int) (bodyWidth / Math.max(1f, config.fontScale));
        narrow = readable < 560;
        columns = readable >= 700 && (config.orientation == Configuration.ORIENTATION_LANDSCAPE ||
                readable >= 950);
        compact = readable < 410;
        inlineUpdates = columns && bodyWidth >= 1040 && config.fontScale <= 1.1f;
        gutter = narrow ? 12 : 16;
        paper = shade(0xfff3f6fa, 0xff0d141e);
        surface = shade(0xffffffff, 0xff182330);
        ink = shade(0xff12263c, 0xffe9f2ff);
        muted = shade(0xff4e6377, 0xffadc1d3);
        blue = shade(0xff075f9d, 0xff96d0ff);
        onBlue = shade(0xffffffff, 0xff072742);
        soft = shade(0xffe2effc, 0xff213c54);
        line = shade(0xffdfe7f0, 0xff2c3b4d);
        track = shade(0xffe4edf7, 0xff34485b);
        bad = shade(0xffac2836, 0xffffafb2);
        caution = shade(0xff8a4b0b, 0xffffce86);
    }

    int shade(int day, int dark) { return night ? dark : day; }
    int dp(int value) { return Math.round(value * density); }

    LinearLayout column() {
        LinearLayout v = new LinearLayout(host);
        v.setOrientation(LinearLayout.VERTICAL);
        return v;
    }

    LinearLayout row() {
        LinearLayout v = new LinearLayout(host);
        v.setOrientation(LinearLayout.HORIZONTAL);
        v.setGravity(Gravity.CENTER_VERTICAL);
        return v;
    }

    LinearLayout.LayoutParams params(int width, int height, int top) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(width, height);
        lp.topMargin = dp(top);
        return lp;
    }

    LinearLayout.LayoutParams flex() { return new LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f); }

    void add(LinearLayout parent, View child, int top) {
        parent.addView(child, params(MATCH_PARENT, WRAP_CONTENT, top));
    }

    GradientDrawable shape(int color, int radius) {
        GradientDrawable bg = new GradientDrawable();
        bg.setCornerRadius(dp(radius));
        bg.setColor(color);
        return bg;
    }

    RippleDrawable tap(int color, int radius) {
        return new RippleDrawable(ColorStateList.valueOf(shade(0x24166498,0x288fcefa)),
                shape(color, radius), shape(0xffffffff, radius));
    }

    LinearLayout card() {
        LinearLayout panel = column();
        GradientDrawable bg = shape(surface, narrow ? 21 : 24);
        bg.setStroke(Math.max(1,dp(1)), line);
        panel.setBackground(bg);
        int side = dp(narrow ? 20 : 24);
        panel.setPadding(side, dp(20), side, dp(20));
        return panel;
    }

    /** The picture shares the action panel. Large text and small windows get a bottom strip. */
    LinearLayout banner(LinearLayout parent) {
        FrameLayout frame = new FrameLayout(host);
        int radius = dp(narrow ? 24 : 28);
        frame.setOutlineProvider(new ViewOutlineProvider() {
            @Override public void getOutline(View view, Outline outline) {
                outline.setRoundRect(0, 0, view.getWidth(), view.getHeight(), radius);
            }
        });
        frame.setClipToOutline(true);
        frame.setBackground(new ArchArtwork(night, narrow, density));
        LinearLayout area = column();
        area.setGravity(Gravity.CENTER_VERTICAL);
        if (!narrow) area.setMinimumHeight(dp(columns ? 215 : 226));
        frame.addView(area, new FrameLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT,
                Gravity.START | Gravity.CENTER_VERTICAL));
        sizeBanner(area, bodyPixels);
        frame.addOnLayoutChangeListener((v, l, t, r, b, oldL, oldT, oldR, oldB) -> {
            if (r > l && r - l != oldR - oldL) sizeBanner(area, r - l);
        });
        add(parent, frame, parent.getChildCount() == 0 ? 0 : gutter);
        return area;
    }

    private void sizeBanner(LinearLayout area, int pixels) {
        int width = Math.max(1, Math.round(pixels / density));
        int inset = dp(narrow ? 22 : columns ? 32 : 25);
        area.setPaddingRelative(inset, dp(narrow ? 22 : 25), dp(narrow ? 22 : 8),
                dp(narrow ? Math.min(144, Math.max(86, width * 42 / 100)) : 26));
        int textWidth = narrow ? MATCH_PARENT : dp(Math.min(529, Math.round(width * (columns ? .51f : .55f))));
        FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) area.getLayoutParams();
        if (lp.width != textWidth) {
            lp.width = textWidth;
            area.setLayoutParams(lp);
        }
    }

    TextView type(CharSequence text, int size, int color, int weight) {
        TextView t = new TextView(host);
        t.setText(text);
        t.setTextColor(color);
        t.setTextSize(size);
        t.setTypeface(Typeface.create(Typeface.DEFAULT, weight, false));
        t.setIncludeFontPadding(false);
        t.setBreakStrategy(Layout.BREAK_STRATEGY_BALANCED);
        if (size >= 22) t.setLetterSpacing(-.025f);
        t.setLineSpacing(0f, size <= 17 ? 1.13f : 1.03f);
        return t;
    }

    TextView text(LinearLayout parent, CharSequence value, int size, int color, int weight, int top) {
        TextView t = type(value, size, color, weight);
        add(parent, t, top);
        return t;
    }

    TextView heading(LinearLayout parent, String value) {
        TextView title = text(parent, value, narrow ? 31 : columns ? 39 : 34, ink, 650, 0);
        title.setAccessibilityHeading(true);
        return title;
    }

    Drawable drawable(int resource, int color, int size) {
        Drawable d = host.getDrawable(resource).mutate();
        d.setTint(color);
        d.setBounds(0,0,dp(size),dp(size));
        return d;
    }

    ImageView icon(int id, int color, int size) {
        ImageView image = new ImageView(host);
        image.setImageResource(id);
        image.setImageTintList(ColorStateList.valueOf(color));
        image.setScaleType(ImageView.ScaleType.CENTER_INSIDE);
        image.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        image.setLayoutParams(params(dp(size),dp(size),0));
        return image;
    }

    Button iconButton(int glyph, String description, Runnable action) {
        Button b = new Button(host, null, android.R.attr.borderlessButtonStyle);
        b.setBackground(tap(0,24));
        b.setStateListAnimator(null);
        b.setMinWidth(0); b.setMinHeight(0);
        b.setPaddingRelative(dp(12),dp(12),dp(12),dp(12));
        b.setCompoundDrawablesRelative(drawable(glyph, muted, 24), null, null, null);
        b.setContentDescription(description);
        b.setTooltipText(description);
        b.setFilterTouchesWhenObscured(true);
        b.setOnClickListener(v -> action.run());
        b.setLayoutParams(params(dp(48), dp(48), 0));
        return b;
    }

    void cardHeading(LinearLayout panel, int symbol, String title) {
        LinearLayout heading = row();
        heading.addView(icon(symbol, blue, 24));
        TextView label = type(title, 20, ink, 590);
        label.setAccessibilityHeading(true);
        LinearLayout.LayoutParams lp = flex(); lp.setMarginStart(dp(12));
        heading.addView(label, lp);
        add(panel, heading, 0);
    }

    void badge(LinearLayout parent, String text, int color, int bg, int id) {
        TextView t = type(text, 13, color, 600);
        t.setGravity(Gravity.CENTER_VERTICAL);
        t.setBackground(shape(bg,18));
        t.setPaddingRelative(dp(10),dp(5),dp(12),dp(5));
        t.setCompoundDrawablesRelative(drawable(id,color,16),null,null,null);
        t.setCompoundDrawablePadding(dp(6));
        LinearLayout.LayoutParams lp=params(WRAP_CONTENT,WRAP_CONTENT,0);
        lp.bottomMargin=dp(9);
        parent.addView(t,lp);
    }

    Button action(String text, int symbol, int fg, int bg, boolean big, Runnable run) {
        Button b = new Button(host, null, android.R.attr.borderlessButtonStyle);
        b.setText(text);
        b.setAllCaps(false);
        b.setTextSize(big ? 16 : 15);
        b.setTextColor(fg);
        b.setTypeface(Typeface.create(Typeface.DEFAULT, 580, false));
        b.setGravity(Gravity.CENTER);
        b.setLetterSpacing(0);
        b.setMinimumHeight(dp(big ? 52 : 48));
        b.setMinHeight(dp(big ? 52 : 48));
        b.setMinWidth(0); b.setMinimumWidth(0);
        b.setIncludeFontPadding(false);
        b.setPaddingRelative(dp(big ? 22 : 18),dp(12),dp(big ? 24 : 20),dp(12));
        b.setBackground(tap(bg,30));
        b.setStateListAnimator(null);
        if (symbol != 0) {
            b.setCompoundDrawablesRelative(drawable(symbol,fg,20),null,null,null);
            b.setCompoundDrawablePadding(dp(10));
        }
        b.setFilterTouchesWhenObscured(true);
        b.setOnClickListener(v -> run.run());
        return b;
    }

    Button restart(String caption, Runnable run) {
        int fill = shade(0xff0b315c, 0xff92d6ff);
        int foreground = shade(0xffffffff, 0xff07243e);
        int medallion = shade(0xff89dbff, 0xff0a365c);
        int power = shade(0xff063458, 0xffdbf4ff);
        Button button = action(caption, 0, foreground, fill, true, run);
        LayerDrawable icon = new LayerDrawable(new Drawable[]{
                shape(medallion, 20), drawable(R.drawable.arch_power, power, 21)});
        icon.setLayerInset(1, dp(7), dp(7), dp(7), dp(7));
        icon.setBounds(0, 0, dp(36), dp(36));
        button.setCompoundDrawablesRelative(icon, null, null, null);
        button.setCompoundDrawablePadding(dp(13));
        button.setMinHeight(dp(62));
        button.setMinimumHeight(dp(62));
        button.setPaddingRelative(dp(13), dp(12), dp(28), dp(12));
        button.setBackground(tap(fill, 34));
        button.setTextSize(18);
        button.setTypeface(Typeface.create(Typeface.DEFAULT, 660, false));
        button.setElevation(dp(4));
        button.setOutlineAmbientShadowColor(0xff102d48);
        button.setOutlineSpotShadowColor(0xff143353);
        return button;
    }

    ProgressBar meter(int fill, int empty) {
        ProgressBar bar = new ProgressBar(host, null, android.R.attr.progressBarStyleHorizontal);
        LayerDrawable d = new LayerDrawable(new Drawable[]{shape(empty, 10),
                new ScaleDrawable(shape(fill, 10), Gravity.START, 1f, 0f)});
        d.setId(0,android.R.id.background);
        d.setId(1,android.R.id.progress);
        bar.setProgressDrawable(d);
        bar.setMax(1000);
        bar.setIndeterminateTintList(ColorStateList.valueOf(fill));
        bar.setPadding(0,0,0,0);
        return bar;
    }

    void divider(LinearLayout box, int top) {
        View rule = new View(host);
        rule.setBackgroundColor(line);
        box.addView(rule, params(MATCH_PARENT,Math.max(1,dp(1)),top));
    }
}
