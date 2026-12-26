package local.homemenu.phone;

import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;

/** The console's buttons at both sides of the screen: where they are, what a finger presses, how they look. */
final class Pad {
    static final int A = 1, B = 1 << 1, SELECT = 1 << 2, START = 1 << 3, RIGHT = 1 << 4, LEFT = 1 << 5, UP = 1 << 6, DOWN = 1 << 7,
            R = 1 << 8, L = 1 << 9, X = 1 << 10, Y = 1 << 11, ZL = 1 << 14, ZR = 1 << 15;
    private static final int[] FACE = {A, B, X, Y};
    private static final int[] COLOURS = {0xFFE4574E, 0xFFE9BE3F, 0xFF4C8FE0, 0xFF55B26A};
    private static final String[] NAMES = {"A", "B", "X", "Y"};

    private final RectF l = new RectF(), zl = new RectF(), r = new RectF(), zr = new RectF(), select = new RectF(), start = new RectF();
    private float stickX, stickY, stickR, crossX, crossY, crossR, faceX, faceY, faceR;

    /** In the columns [0, left) and [right, width), above bottom. */
    void place(float left, float right, float width, float bottom, float density) {
        float side = Math.min(left, width - right), gap = 6 * density;
        float x = left / 2, xr = (right + width) / 2, w = Math.min(side - 2 * gap, 190 * density), h = Math.min(46 * density, bottom * 0.12f);
        zl.set(x - w / 2, gap, x - w / 2 + w * 0.4f, gap + h);
        l.set(zl.right + gap, gap, x + w / 2, gap + h);
        zr.set(xr + w / 2 - w * 0.4f, gap, xr + w / 2, gap + h);
        r.set(xr - w / 2, gap, zr.left - gap, gap + h);
        float top = l.bottom + gap, room = bottom - top;
        stickR = crossR = Math.min(w / 2, room / 4 - gap / 2);
        stickX = crossX = x;
        stickY = top + room / 4;
        crossY = top + room * 3 / 4;
        faceR = Math.min(w / 2, room * 0.30f);
        faceX = xr;
        faceY = top + faceR + gap;
        float y = faceY + faceR + 2 * gap, bh = Math.min(36 * density, h);
        select.set(xr - w / 2, y, xr - gap / 2, y + bh);
        start.set(xr + gap / 2, y, xr + w / 2, y + bh);
    }

    /** The end of the right column's buttons: HOME goes below. */
    float end() { return start.bottom; }

    boolean onStick(float x, float y) { return Math.hypot(x - stickX, y - stickY) < stickR * 1.25f; }

    float axisX(float x, float y) { return axis(x - stickX, x, y); }
    float axisY(float x, float y) { return axis(stickY - y, x, y); }

    private float axis(float v, float x, float y) { // whole at three quarters of the way, and never more than a circle
        float reach = stickR * 0.75f, far = (float) Math.hypot(x - stickX, y - stickY);
        return v / Math.max(reach, far);
    }

    int at(float x, float y) {
        if (over(zl, x, y)) return ZL;
        if (over(l, x, y)) return L;
        if (over(zr, x, y)) return ZR;
        if (over(r, x, y)) return R;
        float dx = x - crossX, dy = y - crossY, far = (float) Math.hypot(dx, dy);
        if (far < crossR * 1.2f) {
            if (far < crossR * 0.18f) return 0;
            int d = 0; // eight directions: two at once near a diagonal
            if (Math.abs(dx) > far * 0.4f) d |= dx > 0 ? RIGHT : LEFT;
            if (Math.abs(dy) > far * 0.4f) d |= dy > 0 ? DOWN : UP;
            return d;
        }
        dx = x - faceX;
        dy = y - faceY;
        if (Math.hypot(dx, dy) < faceR * 1.2f) {
            int d = 0; // between two buttons, both (running and jumping with one thumb)
            for (int i = 0; i < 4; i++)
                if (Math.hypot(x - buttonX(i), y - buttonY(i)) < faceR * 0.47f) d |= FACE[i];
            return d;
        }
        if (over(select, x, y)) return SELECT;
        if (over(start, x, y)) return START;
        return 0;
    }

    private static boolean over(RectF b, float x, float y) {
        float m = b.height() * 0.12f;
        return x >= b.left - m && x < b.right + m && y >= b.top - m && y < b.bottom + m;
    }

    private float buttonX(int i) { return faceX + (i == 0 ? 1 : i == 3 ? -1 : 0) * faceR * 0.62f; }
    private float buttonY(int i) { return faceY + (i == 1 ? 1 : i == 2 ? -1 : 0) * faceR * 0.62f; }

    void draw(Canvas c, Paint p, int held, float x, float y) {
        p.setTypeface(Typeface.DEFAULT_BOLD);
        p.setTextAlign(Paint.Align.CENTER);
        bar(c, p, zl, "ZL", (held & ZL) != 0);
        bar(c, p, l, "L", (held & L) != 0);
        bar(c, p, zr, "ZR", (held & ZR) != 0);
        bar(c, p, r, "R", (held & R) != 0);
        bar(c, p, select, "SELECT", (held & SELECT) != 0);
        bar(c, p, start, "START", (held & START) != 0);
        p.setStyle(Paint.Style.FILL);
        p.setColor(0xFF1B242C);
        c.drawCircle(stickX, stickY, stickR, p);
        p.setColor(x != 0 || y != 0 ? 0xFF71828F : 0xFF465662);
        c.drawCircle(stickX + x * stickR * 0.45f, stickY - y * stickR * 0.45f, stickR * 0.52f, p);
        float arm = crossR * 0.31f;
        int[] ways = {RIGHT, LEFT, UP, DOWN};
        p.setColor(0xFF2B3843);
        c.drawRoundRect(crossX - crossR * 0.95f, crossY - arm, crossX + crossR * 0.95f, crossY + arm, arm * 0.4f, arm * 0.4f, p);
        c.drawRoundRect(crossX - arm, crossY - crossR * 0.95f, crossX + arm, crossY + crossR * 0.95f, arm * 0.4f, arm * 0.4f, p);
        for (int i = 0; i < 4; i++) {
            float ox = (i == 0 ? 1 : i == 1 ? -1 : 0) * crossR * 0.64f, oy = (i == 3 ? 1 : i == 2 ? -1 : 0) * crossR * 0.64f;
            p.setColor((held & ways[i]) != 0 ? 0xFFDDE6EC : 0xFF52636F);
            c.drawCircle(crossX + ox, crossY + oy, arm * 0.42f, p);
        }
        for (int i = 0; i < 4; i++) {
            boolean on = (held & FACE[i]) != 0;
            float size = faceR * 0.36f;
            p.setColor(on ? COLOURS[i] : 0xFF1B242C);
            c.drawCircle(buttonX(i), buttonY(i), size, p);
            p.setColor(on ? 0xFFFFFFFF : COLOURS[i]);
            p.setTextSize(size);
            c.drawText(NAMES[i], buttonX(i), buttonY(i) + size * 0.36f, p);
        }
    }

    private static void bar(Canvas c, Paint p, RectF b, String name, boolean on) {
        float round = b.height() * 0.35f;
        p.setStyle(Paint.Style.FILL);
        p.setColor(on ? 0xFF52636F : 0xFF1B242C);
        c.drawRoundRect(b, round, round, p);
        p.setColor(0xFFDDE6EC);
        p.setTextSize(Math.min(b.height() * 0.42f, b.width() * 0.22f));
        c.drawText(name, b.centerX(), b.centerY() + p.getTextSize() * 0.36f, p);
    }
}
